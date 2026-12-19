#include "rag/presentation/library_window.hpp"
#include "rag/infrastructure/document_reader.hpp"
#include "rag/infrastructure/sqlite_knowledge_store.hpp"
#include "rag/infrastructure/local_embeddings.hpp"
#include "rag/infrastructure/local_path.hpp"
#include "rag/infrastructure/local_llama_provider.hpp"
#include "rag/infrastructure/remote_api_provider.hpp"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QUuid>


static rag::RemoteService remoteService(rag::GuiProvider kind) {
    if (kind == rag::GuiProvider::GroqCloud) return rag::RemoteService::GroqCloud;
    return kind == rag::GuiProvider::Grok ? rag::RemoteService::Xai : rag::RemoteService::OpenAI;
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const rag::DocumentReader reader;
    auto open = [](const std::filesystem::path& path, bool create) -> rag::Result<rag::LibrarySession> {
        if (!rag::isLocalStoragePath(path, create)) return rag::AppError::StoreUnavailable;
        auto result = rag::SqliteKnowledgeStore::open(path, create);
        if (auto* error = std::get_if<rag::AppError>(&result)) return *error;
        auto store = std::get<std::unique_ptr<rag::SqliteKnowledgeStore>>(std::move(result));
        auto* concrete = store.get();
        return rag::LibrarySession{{}, std::move(store), [concrete](const rag::IEmbeddingProvider* model) {
            return concrete->configureSearch(model);
        }, concrete, concrete, concrete, concrete};
    };
    rag::GuiQuestionServices questions;
    questions.ask = [](rag::LibrarySession& session, const rag::QuestionSettings& settings, std::string question,
                       std::stop_token stop, rag::RemoteAccess& denial) -> rag::Result<rag::Answer> {
        auto ask = [&](rag::ILlmProvider& provider) {
            rag::ValidatingLlmProvider verified(provider);
            rag::CachingLlmProvider cached(verified, *session.cache);
            rag::RagService service(*session.store, *session.retriever, cached, session.history);
            return service.ask(std::move(question), stop, &denial);
        };
        if (rag::isRemote(settings.provider)) {
            const auto service = remoteService(settings.provider);
            rag::WindowsApiSecrets secrets(rag::ApiKeySource::CredentialManager);
            rag::WinHttpTransport http;
            rag::RemoteApiProvider provider(http, secrets, settings.remoteModel,
                [service] { return rag::WindowsApiSecrets::credentialScope(service); }, service);
            return ask(provider);
        }
        if (settings.provider == rag::GuiProvider::Local) {
            auto loaded = rag::openLocalLlama(settings.localModel);
            if (auto* error = std::get_if<rag::AppError>(&loaded)) return *error;
            return ask(*std::get<std::unique_ptr<rag::ILlmProvider>>(loaded));
        }
        rag::MockProvider provider;
        return ask(provider);
    };
    questions.saveKey = [](rag::GuiProvider kind, std::wstring_view key) {
        return rag::WindowsApiSecrets::saveKey(remoteService(kind), key, (QString("RagBot-") + QUuid::createUuid().toString(QUuid::WithoutBraces)).toStdWString());
    };
    questions.removeKey = [](rag::GuiProvider kind) { return rag::WindowsApiSecrets::removeKey(remoteService(kind)); };
    const QDir applicationDir(QCoreApplication::applicationDirPath());
    const auto bundledModel = [&](const QString& fileName) {
        const auto path = applicationDir.filePath("models/" + fileName);
        return QFileInfo(path).isFile() ? path : QString{};
    };
    rag::GuiModelPaths models;
    models.embeddings = bundledModel("Qwen3-Embedding-0.6B-Q8_0.gguf");
#ifdef RAG_GUI_LOCAL
    questions.localAvailable = true;
    models.generator = bundledModel("Qwen3-4B-Q4_K_M.gguf");
#endif
    rag::LibraryWindow window(open, rag::openLocalEmbeddings, reader,
                              [](const auto& path) { return rag::isLocalStoragePath(path); },
                              std::move(questions), std::move(models));
    window.show();
    return app.exec();
}
