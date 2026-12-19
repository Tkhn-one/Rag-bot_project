#pragma once

#include "rag/application/services.hpp"
#include <QMainWindow>
#include <QStringList>
#include <functional>
#include <memory>
#include <thread>

class QLabel;
class QTableWidget;
class QPushButton;
class QProgressBar;
class QListWidget;
class QCloseEvent;
class QComboBox;
class QLineEdit;
class QTextEdit;

namespace rag {
struct LibrarySession {
    std::unique_ptr<IEmbeddingProvider> embeddings;
    std::unique_ptr<IKnowledgeStore> store;
    std::function<Result<bool>(const IEmbeddingProvider*)> configure;
    IRetriever* retriever = nullptr;
    IAnswerCacheStore* cache = nullptr;
    IHistoryStore* history = nullptr;
    ICitationSource* sources = nullptr;
};
using OpenLibrary = std::function<Result<LibrarySession>(const std::filesystem::path&, bool)>;
using OpenEmbeddings = std::function<Result<std::unique_ptr<IEmbeddingProvider>>(const std::filesystem::path&)>;
using IsLocalPath = std::function<bool(const std::filesystem::path&)>;
enum class GuiProvider { Mock, OpenAI, Local, Grok, GroqCloud };

constexpr bool isRemote(GuiProvider kind) {
    return kind == GuiProvider::OpenAI || kind == GuiProvider::Grok || kind == GuiProvider::GroqCloud;
}
struct QuestionSettings {
    GuiProvider provider;
    std::string remoteModel;
    std::filesystem::path localModel;
};
using AskQuestion = std::function<Result<Answer>(LibrarySession&, const QuestionSettings&,
                                                 std::string, std::stop_token, RemoteAccess&)>;
struct GuiQuestionServices {
    AskQuestion ask;
    std::function<Result<bool>(GuiProvider, std::wstring_view)> saveKey;
    std::function<Result<bool>(GuiProvider)> removeKey;
    bool localAvailable = false;
};
struct GuiModelPaths {
    QString embeddings;
    QString generator;
};

class LibraryWindow final : public QMainWindow {
public:
    LibraryWindow(OpenLibrary open, OpenEmbeddings embeddings, const IDocumentReader& reader, IsLocalPath isLocal,
                  GuiQuestionServices questions = {}, GuiModelPaths models = {});
    ~LibraryWindow() override;
    void openPath(QString path, bool create);
    void importFiles(QStringList files, QString folder = {});
    void replacePath(DocumentId id, QString path);
    void askQuestion(QString text);
    bool isBusy() const noexcept { return busy_; }
protected:
    void closeEvent(QCloseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
private:
    using Work = std::function<void(std::stop_token, LibrarySession&, bool& selectNewestAnswer)>;
    void chooseLibrary(bool create);
    void start(Work work, bool needsIndex = false, bool create = false, bool reloadHistory = true);
    void updateDocument();
    void removeDocument();
    void refresh(LibrarySnapshot snapshot);
    void refreshHistory(std::vector<HistoryEntry> entries, bool selectNewest = false);
    void showAnswer(int row);
    void showSource(bool openFile = false);
    void changePrivacy(bool library, DocumentPolicy policy);
    void report(QString message);
    void setBusy(bool busy);
    void updateSelectionActions();
    void updatePrivacyHighlight();
    RemoteAccess access_;
    QLabel* privacySummary_;
    QPushButton* selectClosed_;
    DocumentId selectedId() const;
    QLabel* selectionCount_;
    QPushButton *selectAll_, *clearSelection_, *update_, *remove_, *allow_, *restrict_;
    OpenLibrary open_;
    OpenEmbeddings openEmbeddings_;
    IsLocalPath isLocal_;
    GuiQuestionServices questions_;
    const IDocumentReader& reader_;
    QString database_, model_;
    QString localModel_;
    std::jthread worker_;
    bool busy_ = false;
    bool opened_ = false;
    QLabel* title_;
    QLabel* policy_;
    QTableWidget* documents_;
    QListWidget* results_;
    QListWidget* history_;
    QListWidget* citations_;
    QTextEdit* answer_;
    QTextEdit* source_;
    QLineEdit* question_;
    QLineEdit* remoteModel_;
    QLineEdit* grokModel_;
    QLineEdit* groqModel_;
    QComboBox* provider_;
    QPushButton* openCopy_;
    std::filesystem::path verifiedCopy_;
    std::vector<HistoryEntry> entries_;
    QProgressBar* progress_;
    QPushButton* cancel_;
    QList<QPushButton*> libraryActions_, controls_;
};
}
