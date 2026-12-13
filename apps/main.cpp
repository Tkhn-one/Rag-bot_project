#include "rag/application/services.hpp"
#include "rag/infrastructure/document_reader.hpp"
#include "rag/infrastructure/local_embeddings.hpp"
#include "rag/infrastructure/local_llama_provider.hpp"
#include "rag/infrastructure/local_path.hpp"
#include "rag/infrastructure/remote_api_provider.hpp"
#include "rag/infrastructure/sqlite_knowledge_store.hpp"
#include "rag/infrastructure/utf8.hpp"
#include "rag/presentation/cli.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <filesystem>
#include <iostream>
#include <memory>
#include <sstream>
#include <string_view>
#include <vector>

namespace {

void print(DWORD handleId, std::ostream& stream, const std::string& utf8) {
    if (utf8.empty()) {
        return;
    }
    const auto handle = GetStdHandle(handleId);
    DWORD mode = 0;
    if (GetConsoleMode(handle, &mode)) {
        if (const auto wide = rag::decodeUtf8(utf8)) {
            DWORD written = 0;
            if (WriteConsoleW(handle, wide->data(), static_cast<DWORD>(wide->size()),
                              &written, nullptr) && written == wide->size()) {
                return;
            }
        }
    }
    stream << utf8;
}

int usage() {
    print(
        STD_ERROR_HANDLE, std::cerr,
        "Использование: rag_cli <файл.txt|pdf|docx> [<ещё-файл> ...] \"<вопрос>\"\n"
        "               rag_cli --db <база> [--embedding-model <GGUF>] [<файл> ...] \"<вопрос>\"\n"
        "               rag_cli --db <база> [--embedding-model <GGUF>] --local-model <GGUF> [<файл> ...] "
        "\"<вопрос>\"\n"
        "               rag_cli --db <база> [--embedding-model <GGUF>] (--openai | --grok --allow-xai | --groq --allow-groq)\n"
        "                       [--model <ID>] [--dev-env-key] [--credential-scope <метка>] \"<вопрос>\"\n"
        "               rag_cli --documents <база>\n"
        "               rag_cli --policy <база> library|document <ID для document> allow-remote|local-only\n"
        "               rag_cli --update <база> <ID> [--embedding-model <GGUF>] <файл>\n"
        "               rag_cli --delete <база> <ID> [--confirm]\n"
        "               rag_cli --clear-unknown <база> [--confirm]\n"
        "               rag_cli --source <база> <номер записи истории> <номер цитаты>\n"
        "               rag_cli --history <база>\n"
        "               rag_cli --clear-history <база>\n"
        "               rag_cli --reindex <база> [--embedding-model <GGUF>]\n");
    return 2;
}

std::optional<rag::DocumentId> parseDocumentId(std::wstring_view value) {
    const auto text = rag::encodeUtf8(value);
    if (!text || text->empty()) return std::nullopt;
    rag::DocumentId id = 0;
    const auto end = text->data() + text->size();
    const auto parsed = std::from_chars(text->data(), end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end || id == 0) return std::nullopt;
    return id;
}

std::optional<std::string> parseProfileLabel(std::wstring_view value, bool qualifiedModel) {
    constexpr std::wstring_view allowed =
        L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-.:";
    const auto validPart = [allowed](std::wstring_view part) {
        return !part.empty() && !part.starts_with(L"--") && part.find_first_not_of(allowed) == part.npos;
    };
    if (value.size() > 128) return std::nullopt;
    const auto slash = qualifiedModel ? value.find(L'/') : value.npos;
    if (!validPart(value.substr(0, slash)) || (slash != value.npos && !validPart(value.substr(slash + 1))))
        return std::nullopt;
    return rag::encodeUtf8(value);
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    const auto command = argc > 1 ? std::wstring_view(argv[1]) : std::wstring_view{};
    if (command == L"--update" || command == L"--delete" || command == L"--clear-unknown") {
        const bool update = command == L"--update";
        const bool remove = command == L"--delete";
        if ((update && argc != 5 && argc != 7) || (remove && argc != 4 && argc != 5) ||
            (!update && !remove && argc != 3 && argc != 4))
            return usage();
        if (!rag::isLocalStoragePath(argv[2])) return usage();
        const auto id = (update || remove) ? parseDocumentId(argv[3]) : std::optional<rag::DocumentId>{};
        if ((update || remove) && !id) return usage();
        const bool confirm = !update && std::wstring_view(argv[argc - 1]) == L"--confirm";
        if ((remove && argc == 5 && !confirm) || (!update && !remove && argc == 4 && !confirm))
            return usage();
        if (update && argc == 7 && std::wstring_view(argv[4]) != L"--embedding-model") return usage();
        auto opened = rag::SqliteKnowledgeStore::open(argv[2], false);
        auto reportError = [&](rag::AppError error) {
            print(STD_ERROR_HANDLE, std::cerr, std::string(rag::describeError(error)) + "\n");
            return 1;
        };
        if (const auto *error = std::get_if<rag::AppError>(&opened)) return reportError(*error);
        auto &store = *std::get<std::unique_ptr<rag::SqliteKnowledgeStore>>(opened);
        if (update) {
            std::unique_ptr<rag::IEmbeddingProvider> embeddings;
            if (argc == 7) {
                auto model = rag::openLocalEmbeddings(argv[5]);
                if (auto *error = std::get_if<rag::AppError>(&model)) return reportError(*error);
                embeddings = std::get<std::unique_ptr<rag::IEmbeddingProvider>>(std::move(model));
            }
            auto configured = store.configureSearch(embeddings.get());
            if (auto *error = std::get_if<rag::AppError>(&configured)) return reportError(*error);
            const rag::DocumentReader reader;
            auto result = rag::IndexingService(reader, store).update(*id, argv[argc - 1]);
            if (auto *error = std::get_if<rag::AppError>(&result)) return reportError(*error);
            print(STD_OUTPUT_HANDLE, std::cout,
                  "Активный ID документа: " + std::to_string(std::get<rag::ImportReport>(result).documentId) +
                      "\n");
            return 0;
        }
        auto countsText = [](const rag::ContextCounts &counts) {
            return "история: " + std::to_string(counts.history) + ", кэш: " + std::to_string(counts.cache) +
                   "\n";
        };
        if (!remove) {
            auto counts = confirm ? store.clearUnknownContext() : store.unknownContextCounts();
            if (auto *error = std::get_if<rag::AppError>(&counts)) return reportError(*error);
            print(STD_OUTPUT_HANDLE, std::cout,
                  (confirm ? "Удалены старые записи — " : "Записи с неизвестным контекстом — ") +
                      countsText(std::get<rag::ContextCounts>(counts)));
            if (!confirm) print(STD_OUTPUT_HANDLE, std::cout, "Для отдельной очистки добавьте --confirm.\n");
            return 0;
        }
        auto preview = store.deletionPlan(*id);
        if (auto *error = std::get_if<rag::AppError>(&preview)) return reportError(*error);
        const auto &plan = std::get<rag::DeletionPlan>(preview);
        if (plan.unknown.history || plan.unknown.cache) {
            print(STD_ERROR_HANDLE, std::cerr,
                  "Удаление заблокировано: неизвестный контекст — " + countsText(plan.unknown) +
                      "Выполните отдельную очистку --clear-unknown.\n");
            return 1;
        }
        print(STD_OUTPUT_HANDLE, std::cout,
              "Будут удалены все версии документа и связанные записи — " + countsText(plan.linked));
        if (!confirm) {
            print(STD_OUTPUT_HANDLE, std::cout, "Для удаления добавьте --confirm.\n");
            return 0;
        }
        auto result = store.deleteDocument(*id);
        if (auto *error = std::get_if<rag::AppError>(&result)) return reportError(*error);
        const auto &removed = std::get<rag::DeletionReport>(result);
        if (!removed.removed) {
            print(STD_ERROR_HANDLE, std::cerr,
                  "Удаление заблокировано: неизвестный контекст — " + countsText(removed.unknown));
            return 1;
        }
        print(STD_OUTPUT_HANDLE, std::cout, "Документ удалён.\n");
        if (removed.pendingCopies)
            print(STD_ERROR_HANDLE, std::cerr,
                  "Некоторые копии недоступны для удаления; очистка будет повторена при открытии базы.\n");
        return 0;
    }
    if (command == L"--source") {
        if (argc != 5) return usage();
        const auto entry = parseDocumentId(argv[3]);
        const auto claim = parseDocumentId(argv[4]);
        if (!entry || !claim) return usage();
        if (!rag::isLocalStoragePath(argv[2])) {
            print(STD_ERROR_HANDLE, std::cerr, "Укажите существующую локальную базу.\n");
            return 1;
        }
        auto opened = rag::SqliteKnowledgeStore::open(argv[2], false);
        if (const auto* error = std::get_if<rag::AppError>(&opened)) {
            print(STD_ERROR_HANDLE, std::cerr, std::string(rag::describeError(*error)) + '\n');
            return 1;
        }
        auto& store = *std::get<std::unique_ptr<rag::SqliteKnowledgeStore>>(opened);
        std::ostringstream output, errors;
        const int status = rag::runSourceCli(store, store, *entry, *claim, output, errors);
        print(STD_OUTPUT_HANDLE, std::cout, output.str());
        print(STD_ERROR_HANDLE, std::cerr, errors.str());
        return status;
    }
    const bool viewHistory = command == L"--history";
    const bool clearHistory = command == L"--clear-history";
    const bool historyCommand = viewHistory || clearHistory;
    const bool documents = command == L"--documents";
    const bool setPolicy = command == L"--policy";
    const bool policyCommand = documents || setPolicy;
    const bool reindex = command == L"--reindex";
    const bool useDatabase = command == L"--db" || reindex || policyCommand || historyCommand;
    if ((useDatabase && argc < 3) || ((historyCommand || documents) && argc != 3)) return usage();

    std::optional<rag::DocumentId> document;
    std::optional<rag::DocumentPolicy> policy;
    if (setPolicy) {
        if (argc != 5 && argc != 6) return usage();
        const std::wstring_view scope(argv[3]);
        if (scope == L"document" && argc == 6) {
            document = parseDocumentId(argv[4]);
            if (!document) return usage();
        } else if (scope != L"library" || argc != 5) {
            return usage();
        }
        const std::wstring_view value(argv[argc - 1]);
        if (value == L"allow-remote") {
            policy = rag::DocumentPolicy::AllowRemote;
        } else if (value == L"local-only") {
            policy = rag::DocumentPolicy::LocalOnly;
        } else {
            return usage();
        }
    }

    int firstFile = useDatabase ? 3 : 1;
    const wchar_t* embeddingModel = nullptr;
    if (!historyCommand && !policyCommand && argc > firstFile &&
        std::wstring_view(argv[firstFile]) == L"--embedding-model") {
        if (argc <= firstFile + 1) return usage();
        embeddingModel = argv[firstFile + 1];
        firstFile += 2;
    }

    const auto optionName = command == L"--db" && argc > firstFile ? std::wstring_view(argv[firstFile]) : std::wstring_view{};
    const bool grok = optionName == L"--grok";
    const bool groq = optionName == L"--groq";
    const bool external = groq || grok || optionName == L"--openai";
    const wchar_t* generationModel = nullptr;
    if (command == L"--db" && argc > firstFile && std::wstring_view(argv[firstFile]) == L"--local-model") {
        if (firstFile + 2 >= argc || std::wstring_view(argv[firstFile + 1]).starts_with(L"--")) return usage();
        generationModel = argv[firstFile + 1];
        firstFile += 2;
        for (int i = firstFile; i < argc; ++i) {
            if (std::wstring_view(argv[i]).starts_with(L"--")) return usage();
        }
    }
    auto keySource = rag::ApiKeySource::CredentialManager;
    std::optional<std::string> modelId;
    std::optional<std::string> credentialScope;
    if (external) {
        ++firstFile;
        bool consent = false;
        while (firstFile < argc - 1) {
            const std::wstring_view flag(argv[firstFile++]);
            if (!consent && ((grok && flag == L"--allow-xai") || (groq && flag == L"--allow-groq"))) {
                consent = true;
            } else if (flag == L"--dev-env-key" && keySource == rag::ApiKeySource::CredentialManager) {
                keySource = rag::ApiKeySource::DevelopmentEnvironment;
            } else if ((flag == L"--model" || flag == L"--credential-scope") && firstFile < argc - 1) {
                auto& option = flag == L"--model" ? modelId : credentialScope;
                if (option) return usage();
                option = parseProfileLabel(argv[firstFile++], groq && flag == L"--model");
                if (!option) return usage();
            } else {
                return usage();
            }
        }
        if (groq && !consent) {
            print(STD_ERROR_HANDLE, std::cerr, "Для отправки вопроса и фрагментов в GroqCloud укажите --allow-groq.\n");
            return 2;
        }
        if (grok && !consent) {
            print(STD_ERROR_HANDLE, std::cerr, "Для отправки вопроса и фрагментов в xAI укажите --allow-xai.\n");
            return 2;
        }
    }
    if ((reindex && argc != firstFile) ||
        (!historyCommand && !policyCommand && !reindex &&
         (argc <= firstFile || (!useDatabase && argc <= firstFile + 1) ||
          (external && std::wstring_view(argv[argc - 1]).starts_with(L"--"))))) {
        return usage();
    }

    if ((generationModel || historyCommand) && !rag::isLocalStoragePath(argv[2], true)) {
        print(STD_ERROR_HANDLE, std::cerr, "Укажите базу на локальном диске.\n");
        return 1;
    }
    std::vector<std::filesystem::path> files;
    bool rejectedDocument = false;
    if (!policyCommand && !historyCommand && !reindex) {
        for (int i = firstFile; i < argc - 1; ++i) {
            if (generationModel && !rag::isLocalStoragePath(argv[i], true)) {
                print(STD_ERROR_HANDLE, std::cerr, rag::encodeUtf8(argv[i]).value_or("<путь>") +
                      ": для локального импорта укажите доступный файл на локальном диске.\n");
                rejectedDocument = true;
                continue;
            }
            files.emplace_back(argv[i]);
        }
        if (rejectedDocument && files.empty()) return 1;
    }
    auto opened = useDatabase ? rag::SqliteKnowledgeStore::open(argv[2], command == L"--db" && !external)
                              : rag::SqliteKnowledgeStore::openInMemory();
    if (const auto* error = std::get_if<rag::AppError>(&opened)) {
        print(STD_ERROR_HANDLE, std::cerr, std::string(rag::describeError(*error)) + '\n');
        return 1;
    }
    auto store = std::get<std::unique_ptr<rag::SqliteKnowledgeStore>>(std::move(opened));
    std::ostringstream output;
    std::ostringstream errors;
    if (historyCommand || policyCommand) {
        const int status = historyCommand ? rag::runHistoryCli(*store, clearHistory, output, errors)
                                          : rag::runPolicyCli(*store, document, policy, output, errors);
        print(STD_OUTPUT_HANDLE, std::cout, output.str());
        print(STD_ERROR_HANDLE, std::cerr, errors.str());
        return status;
    }

    std::unique_ptr<rag::IEmbeddingProvider> embeddings;
    if (embeddingModel) {
        auto model = rag::openLocalEmbeddings(embeddingModel);
        if (const auto* error = std::get_if<rag::AppError>(&model)) {
            print(STD_ERROR_HANDLE, std::cerr, std::string(rag::describeError(*error)) + '\n');
            return 1;
        }
        embeddings = std::get<std::unique_ptr<rag::IEmbeddingProvider>>(std::move(model));
    }
    auto configured = store->configureSearch(embeddings.get(), {}, reindex);
    if (const auto* error = std::get_if<rag::AppError>(&configured)) {
        print(STD_ERROR_HANDLE, std::cerr, std::string(rag::describeError(*error)) + '\n');
        return 1;
    }
    if (reindex) {
        print(STD_OUTPUT_HANDLE, std::cout, "Поисковый индекс перестроен.\n");
        return 0;
    }
    const auto question = rag::encodeUtf8(argv[argc - 1]);
    if (!question) {
        print(STD_ERROR_HANDLE, std::cerr, "Не удалось прочитать вопрос.\n");
        return 2;
    }

    auto runQuestion = [&](rag::ILlmProvider& provider) {
        const rag::DocumentReader reader;
        rag::IndexingService index(reader, *store);
        rag::ValidatingLlmProvider validated(provider);
        rag::CachingLlmProvider cached(validated, *store);
        rag::RagService service(*store, *store, cached, store.get());
        const auto status = rag::runCli(index, service, files, *question, provider.profile(), output, errors,
                                        groq ? "GroqCloud" : grok ? "xAI" : "OpenAI");
        print(STD_OUTPUT_HANDLE, std::cout, output.str());
        print(STD_ERROR_HANDLE, std::cerr, errors.str());
        return status == 0 && rejectedDocument ? 1 : status;
    };

    if (generationModel) {
        auto loaded = rag::openLocalLlama(generationModel);
        if (const auto* error = std::get_if<rag::AppError>(&loaded)) {
            print(STD_ERROR_HANDLE, std::cerr, std::string(rag::describeError(*error)) + '\n');
            return 1;
        }
        return runQuestion(*std::get<std::unique_ptr<rag::ILlmProvider>>(loaded));
    }
    if (external) {
        rag::WinHttpTransport transport;
        const rag::WindowsApiSecrets secrets(keySource);
        const auto service = groq ? rag::RemoteService::GroqCloud :
                             grok ? rag::RemoteService::Xai : rag::RemoteService::OpenAI;
        const auto model = modelId.value_or(groq ? "openai/gpt-oss-120b" :
                                            grok ? "grok-4.7" : std::string(rag::RemoteApiProvider::defaultModel));
        rag::RemoteApiProvider remote(transport, secrets, model, [=]() -> rag::Result<std::string> {
            if (keySource == rag::ApiKeySource::DevelopmentEnvironment)
                return "env:" + credentialScope.value_or("default");
            auto scope = rag::WindowsApiSecrets::credentialScope(service);
            if (credentialScope && std::holds_alternative<std::string>(scope))
                std::get<std::string>(scope) += ":" + *credentialScope;
            return scope;
        }, service);
        return runQuestion(remote);
    }
    rag::MockProvider mock;
    return runQuestion(mock);
}
