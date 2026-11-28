#include "rag/presentation/library_window.hpp"
#include "rag/infrastructure/document_reader.hpp"
#include "rag/infrastructure/sqlite_knowledge_store.hpp"
#include "rag/infrastructure/local_embeddings.hpp"
#include "rag/infrastructure/local_path.hpp"
#include <QApplication>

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
        }};
    };
    rag::LibraryWindow window(open, rag::openLocalEmbeddings, reader,
                              [](const auto& path) { return rag::isLocalStoragePath(path); });
    window.show();
    return app.exec();
}
