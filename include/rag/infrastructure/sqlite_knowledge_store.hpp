#pragma once

#include "rag/application/ports.hpp"

#include <memory>

struct sqlite3;

namespace rag {

class SqliteKnowledgeStore final : public IKnowledgeStore, public IAnswerCacheStore, public IHistoryStore, public IRetriever, public ICitationSource {
public:
    static Result<std::unique_ptr<SqliteKnowledgeStore>> open(const std::filesystem::path& path,
                                                              bool createIfMissing = true);
    static Result<std::unique_ptr<SqliteKnowledgeStore>> openInMemory();
    bool isManagedSourcePath(const std::filesystem::path& path) const override;

    Result<ImportReport> importSource(const std::filesystem::path& path, const ParseSource& parse) override;
    Result<ImportReport> importSource(const std::filesystem::path& path, const ParseSource& parse,
                                      std::stop_token stop) override;
    Result<ImportReport> updateSource(DocumentId id, const std::filesystem::path &path,
                                      const ParseSource &parse, std::stop_token stop = {}) override;
    Result<DeletionPlan> deletionPlan(DocumentId id) const override;
    Result<DeletionReport> deleteDocument(DocumentId id) override;
    Result<ContextCounts> unknownContextCounts() const override;
    Result<ContextCounts> clearUnknownContext() override;
    Result<CitationSource> resolveSource(const IndexRevision& revision, const Citation& citation) const override;
    Result<std::size_t> save(std::string source, std::string content,
                             std::vector<DocumentLine> lines, DocumentPolicy policy,
                             std::string positionLayout = {}) override;
    Result<LibrarySnapshot> snapshot() const override;
    Result<Answer> runRemoteQuestion(const RemoteQuestion& question) const override;
    Result<bool> setLibraryPolicy(DocumentPolicy policy) override;
    Result<bool> setDocumentPolicies(std::span<const DocumentId> ids, DocumentPolicy policy) override;
    Result<std::optional<GenerationResult>> lookup(const GenerationRequest& request) const override;
    Result<bool> remember(const GenerationRequest& request, const GenerationResult& result) override;
    Result<bool> appendHistory(const std::string& question, const IndexRevision& revision,
                               const ModelProfile& profile, const Answer& answer) override;
    Result<std::vector<HistoryEntry>> history() const override;
    Result<bool> clearHistory() override;
    // Provider is local and must outlive subsequent indexing and search operations.
    Result<bool> configureSearch(const IEmbeddingProvider* provider, SearchSettings settings = {}, bool rebuild = false);
    Result<std::vector<Chunk>> retrieve(const Question& question, const LibrarySnapshot& library) const override;
    Result<std::vector<Chunk>> retrieve(const Question& question, const LibrarySnapshot& library,
                                       std::stop_token stop) const override;

private:
    struct CloseDatabase {
        void operator()(sqlite3* database) const noexcept;
    };
    using Database = std::unique_ptr<sqlite3, CloseDatabase>;

    explicit SqliteKnowledgeStore(Database database) : database_(std::move(database)) {}

    Result<ImportReport> importManaged(const std::filesystem::path &path, const ParseSource &parse,
                                       std::optional<DocumentId> replace, std::stop_token stop = {});
    Result<std::size_t> cleanupSources();
    Database database_;
    const IEmbeddingProvider* embeddings_ = nullptr;
    SearchSettings settings_;
};

}  // namespace rag
