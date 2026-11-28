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

namespace rag {
struct LibrarySession {
    std::unique_ptr<IEmbeddingProvider> embeddings;
    std::unique_ptr<IKnowledgeStore> store;
    std::function<Result<bool>(const IEmbeddingProvider*)> configure;
};
using OpenLibrary = std::function<Result<LibrarySession>(const std::filesystem::path&, bool)>;
using OpenEmbeddings = std::function<Result<std::unique_ptr<IEmbeddingProvider>>(const std::filesystem::path&)>;
using IsLocalPath = std::function<bool(const std::filesystem::path&)>;

class LibraryWindow final : public QMainWindow {
public:
    LibraryWindow(OpenLibrary open, OpenEmbeddings embeddings, const IDocumentReader& reader, IsLocalPath isLocal);
    ~LibraryWindow() override;
    void openPath(QString path, bool create);
    void importFiles(QStringList files, QString folder = {});
    void replacePath(DocumentId id, QString path);
    bool isBusy() const noexcept { return busy_; }
protected:
    void closeEvent(QCloseEvent* event) override;
private:
    using Work = std::function<void(std::stop_token, LibrarySession&)>;
    void chooseLibrary(bool create);
    void start(Work work, bool needsIndex = false, bool create = false);
    void updateDocument();
    void removeDocument();
    void refresh(LibrarySnapshot snapshot);
    void report(QString message);
    void setBusy(bool busy);
    DocumentId selectedId() const;
    OpenLibrary open_;
    OpenEmbeddings openEmbeddings_;
    IsLocalPath isLocal_;
    const IDocumentReader& reader_;
    QString database_, model_;
    std::jthread worker_;
    bool busy_ = false;
    bool opened_ = false;
    QLabel* title_;
    QLabel* policy_;
    QTableWidget* documents_;
    QListWidget* results_;
    QProgressBar* progress_;
    QPushButton* cancel_;
    QList<QPushButton*> libraryActions_, controls_;
};
}
