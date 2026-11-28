#include "rag/presentation/library_window.hpp"
#include "rag/infrastructure/document_reader.hpp"
#include "rag/infrastructure/sqlite_knowledge_store.hpp"
#include "rag/infrastructure/local_path.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QDir>
#include <QListWidget>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QMessageBox>
#include <atomic>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Predicate> void waitUntil(Predicate predicate) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < 15000) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    require(predicate(), "GUI operation timed out");
}
void write(const QString& path, const QByteArray& data) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(), "fixture write failed");
}
class ControlledReader final : public rag::IDocumentReader {
public:
    mutable std::atomic_bool entered = false;
    std::atomic_bool block = false;
    rag::Result<rag::ExtractedDocument> read(const std::filesystem::path& path) const override {
        if (block.load()) {
            entered = true;
            for (int i = 0; i < 200 && block.load(); ++i) QThread::msleep(5);
        }
        return reader_.read(path);
    }
private:
    rag::DocumentReader reader_;
};
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        require(argc == 2, "expected demo path");
        QTemporaryDir temp(QDir::current().filePath("gui-test-XXXXXX"));
        require(temp.isValid(), "create test directory");
        QDir root(temp.path());
        require(root.mkdir("inputs"), "create input folder");
        const auto folder = root.filePath("inputs");
        const auto demo = QString::fromLocal8Bit(argv[1]);
        write(QDir(folder).filePath("test.txt"), "Budget 20 days");
        write(QDir(folder).filePath("broken.pdf"), "not a PDF");
        require(QFile::copy(QDir(demo).filePath("backup-protocol.pdf"), QDir(folder).filePath("protocol.pdf")), "copy PDF");
        require(QFile::copy(QDir(demo).filePath("backup-register.docx"), QDir(folder).filePath("register.docx")), "copy DOCX");
        const auto db = root.filePath("library.sqlite");
        ControlledReader reader;
        auto open = [](const std::filesystem::path& path, bool create) -> rag::Result<rag::LibrarySession> {
            auto result = rag::SqliteKnowledgeStore::open(path, create);
            if (auto* error = std::get_if<rag::AppError>(&result)) return *error;
            auto store = std::get<std::unique_ptr<rag::SqliteKnowledgeStore>>(std::move(result));
            auto* concrete = store.get();
            return rag::LibrarySession{{}, std::move(store), [concrete](const rag::IEmbeddingProvider* model) {
                return concrete->configureSearch(model);
            }};
        };
        rag::LibraryWindow window(open, {}, reader,
                                  [](const auto& path) { return rag::isLocalStoragePath(path); });
        window.show();
        auto* table = window.findChild<QTableWidget*>("documents");
        auto* results = window.findChild<QListWidget*>("results");
        auto* cancel = window.findChild<QPushButton*>("cancelOperation");
        require(table && results && cancel, "widgets available");
        window.openPath(db, true);
        waitUntil([&] { return !window.isBusy(); });
        window.importFiles({}, folder);
        waitUntil([&] { return !window.isBusy(); });
        if (table->rowCount() != 3) {
            std::cerr << "Rows: " << table->rowCount() << '\n';
            for (int i = 0; i < results->count(); ++i)
                std::cerr << results->item(i)->text().toStdString() << '\n';
        }
        require(table->rowCount() == 3, "mixed folder imports three valid documents");
        bool failedPdf = false;
        for (int i = 0; i < results->count(); ++i) {
            const auto text = results->item(i)->text();
            if (text.startsWith("broken.pdf —") && !text.contains("Готово")) failedPdf = true;
        }
        require(failedPdf, "broken PDF status reported");
        const auto late = root.filePath("cancel.txt");
        write(late, "Must not be published");
        reader.block = true;
        window.importFiles({late});
        waitUntil([&] { return reader.entered.load(); });
        require(cancel->isEnabled(), "GUI still responds during read");
        cancel->click();
        reader.block = false;
        waitUntil([&] { return !window.isBusy(); });
        require(table->rowCount() == 3, "cancelled document absent");
        window.openPath(db, false);
        waitUntil([&] { return !window.isBusy(); });
        require(table->rowCount() == 3, "cancelled document absent after reopen");
        const auto changed = root.filePath("revision.txt");
        write(changed, "New version 40 days");
        const auto oldId = table->item(0, 0)->data(Qt::UserRole).toULongLong();
        window.replacePath(oldId, changed);
        waitUntil([&] { return !window.isBusy(); });
        require(table->rowCount() == 3, "replacement preserves count");
        int newRow = -1;
        for (int i = 0; i < table->rowCount(); ++i) {
            if (table->item(i, 1)->text() == "revision.txt") newRow = i;
        }
        require(newRow >= 0 && table->item(newRow, 0)->data(Qt::UserRole).toULongLong() != oldId,
                "replacement has a different ID");
        QPushButton* remove = nullptr;
        for (auto* button : window.findChildren<QPushButton*>()) {
            if (button->text() == "Удалить") remove = button;
        }
        require(remove, "delete button");
        table->selectRow(newRow);
        QTimer confirm;
        confirm.setInterval(10);
        QObject::connect(&confirm, &QTimer::timeout, &window, [] {
            for (auto* widget : QApplication::topLevelWidgets()) {
                if (auto* box = qobject_cast<QMessageBox*>(widget); box && box->isVisible())
                    box->button(QMessageBox::Yes)->click();
            }
        });
        confirm.start();
        remove->click();
        waitUntil([&] { return !window.isBusy(); });
        confirm.stop();
        require(table->rowCount() == 2, "confirmed deletion removes the document");
        std::cout << "Mixed folder, cancellation, persistence, update and confirmed deletion verified.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
