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
#include <QToolTip>
#include <QMessageBox>
#include <QMouseEvent>
#include <QtTest/QTest>
#include <QLabel>
#include <QTextEdit>
#include <QComboBox>
#include <QInputDialog>
#include <QLineEdit>
#include <atomic>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Predicate> void waitUntil(Predicate predicate, int timeout = 15000) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeout) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    require(predicate(), "GUI operation timed out");
}
void processEventsFor(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
}
void write(const QString& path, const QByteArray& data) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(), "fixture write failed");
}
void click(QWidget* widget, QPoint position, Qt::MouseButton button = Qt::LeftButton) {
    const QPointF global = widget->mapToGlobal(position);
    QMouseEvent press(QEvent::MouseButtonPress, position, global, button, button, Qt::NoModifier);
    QCoreApplication::sendEvent(widget, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, position, global, button, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(widget, &release);
}
class ControlledCitationSource final : public rag::ICitationSource {
public:
    const rag::ICitationSource* inner = nullptr;
    std::atomic_bool fail = false;

    rag::Result<rag::CitationSource> resolveSource(const rag::IndexRevision& revision,
                                                  const rag::Citation& citation) const override {
        if (fail.load()) return rag::AppError::InvalidCitation;
        return inner->resolveSource(revision, citation);
    }
};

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
        ControlledCitationSource citationSource;
        auto open = [&citationSource](const std::filesystem::path& path, bool create) -> rag::Result<rag::LibrarySession> {
            auto result = rag::SqliteKnowledgeStore::open(path, create);
            if (auto* error = std::get_if<rag::AppError>(&result)) return *error;
            auto store = std::get<std::unique_ptr<rag::SqliteKnowledgeStore>>(std::move(result));
            auto* concrete = store.get();
            citationSource.inner = concrete;
            return rag::LibrarySession{{}, std::move(store), [concrete](const rag::IEmbeddingProvider* model) {
                return concrete->configureSearch(model);
            }, concrete, concrete, concrete, &citationSource};
        };
        std::atomic_int generatorCalls = 0;
        std::atomic_bool generationEntered = false;
        auto expectedKeyOwner = rag::GuiProvider::Grok;
        int keyWrites = 0, keyRemovals = 0;
        rag::GuiQuestionServices questions;
        questions.saveKey = [&](rag::GuiProvider kind, std::wstring_view key) -> rag::Result<bool> {
            require(kind == expectedKeyOwner && key == L"fixture-key", "expected masked fixture key");
            ++keyWrites;
            return true;
        };
        questions.removeKey = [&](rag::GuiProvider kind) -> rag::Result<bool> { require(kind == expectedKeyOwner, "remove selected key"); ++keyRemovals; return true; };
        questions.ask = [&](rag::LibrarySession& session, const rag::QuestionSettings& settings, std::string text,
                           std::stop_token stop, rag::RemoteAccess& denial) -> rag::Result<rag::Answer> {
            class Probe final : public rag::ILlmProvider {
            public:
                Probe(rag::GuiProvider kind, std::atomic_int& calls, std::atomic_bool& entered)
                    : kind_(kind), calls_(calls), entered_(entered) {}
                rag::ModelProfile profile() const override {
                    return {rag::isRemote(kind_) ? rag::ProcessingType::Remote : rag::ProcessingType::Local,
                            "gui-test"};
                }
                rag::Result<rag::GenerationResult> generate(const rag::GenerationRequest& request) override {
                    ++calls_;
                    if (request.question.text() == "Budget cancel") {
                        entered_ = true;
                        for (int i = 0; i < 200 && !request.stop.stop_requested(); ++i) QThread::msleep(5);
                    }
                    return rag::MockProvider{}.generate(request);
                }
            private:
                rag::GuiProvider kind_;
                std::atomic_int& calls_;
                std::atomic_bool& entered_;
            } provider(settings.provider, generatorCalls, generationEntered);
            rag::ValidatingLlmProvider valid(provider);
            rag::CachingLlmProvider cached(valid, *session.cache);
            return rag::RagService(*session.store, *session.retriever, cached, session.history)
                .ask(std::move(text), stop, &denial);
        };
        rag::LibraryWindow window(open, {}, reader,
                                  [](const auto& path) { return rag::isLocalStoragePath(path); }, std::move(questions));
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
        for (int row = 0; row < table->rowCount(); ++row) {
            for (int column = 0; column < table->columnCount(); ++column) {
                const auto* cell = table->item(row, column);
                require(!cell->text().isEmpty() && cell->toolTip() == cell->text(), "full document cell tooltip");
            }
        }
        auto* viewport = table->viewport();
        const auto firstCell = table->visualItemRect(table->item(0, 1)).center();
        const auto privacyCell = table->visualItemRect(table->item(0, 4)).center();
        QMouseEvent hover(QEvent::MouseMove, privacyCell, viewport->mapToGlobal(privacyCell),
                          Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(viewport, &hover);
        processEventsFor(800);
        require(!QToolTip::isVisible(), "document tooltip does not appear before its delay");
        waitUntil([] { return QToolTip::isVisible(); }, 700);
        require(QToolTip::text() == table->item(0, 4)->text(), "delayed tooltip shows the full privacy value");
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(viewport, &leave);
        processEventsFor(200);
        require(QToolTip::isVisible(), "tooltip stays briefly after the cursor leaves");
        waitUntil([] { return !QToolTip::isVisible(); }, 400);
        click(viewport, firstCell);
        require(table->selectionModel()->hasSelection(), "click selects the document");
        click(results->viewport(), results->viewport()->rect().center(), Qt::RightButton);
        waitUntil([&] { return !table->currentIndex().isValid() && !table->selectionModel()->hasSelection(); });
        click(viewport, firstCell);
        const auto blank = viewport->rect().bottomLeft() + QPoint(8, -2);
        require(!table->indexAt(blank).isValid(), "document table has a blank area");
        click(viewport, blank);
        waitUntil([&] { return !table->currentIndex().isValid() && !table->selectionModel()->hasSelection(); });
        QPushButton* ask = nullptr;
        for (auto* button : window.findChildren<QPushButton*>()) {
            if (button->text() == "Задать вопрос") ask = button;
        }
        require(ask, "ask button available");
        click(viewport, firstCell);
        click(ask, ask->rect().center());
        waitUntil([&] { return !table->currentIndex().isValid() && !table->selectionModel()->hasSelection(); });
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
        auto action = [&](const QString& name) {
            for (auto* item : window.findChildren<QPushButton*>())
                if (item->text() == name) return item;
            throw std::runtime_error("missing document action");
        };
        auto* count = window.findChild<QLabel*>("selectionCount");
        auto checkSelection = [&](int n) {
            require(count && count->text() == QStringLiteral("Выбрано: %1").arg(n) &&
                    table->selectionModel()->selectedRows().size() == n, "selected row count");
            require(action("Удалить")->isEnabled() == (n == 1) && action("Обновить")->isEnabled() == (n == 1) &&
                    action("Разрешить выбранные")->isEnabled() == (n > 0), "document actions follow selection");
        };
        checkSelection(0);
        const auto lastCell = table->visualItemRect(table->item(2, 1)).center();
        click(viewport, firstCell);
        checkSelection(1);
        // Deliver modified clicks through the window so Qt tracks the keyboard modifiers.
        QTest::mouseClick(window.windowHandle(), Qt::LeftButton, Qt::ShiftModifier, viewport->mapTo(&window, lastCell));
        checkSelection(3);
        action("Снять выделение")->click();
        checkSelection(0);
        QTest::keyClick(table, Qt::Key_A, Qt::ControlModifier);
        checkSelection(3);
        action("Снять выделение")->click();
        auto* allButton = action("Выделить все");
        click(allButton, allButton->rect().center());
        QCoreApplication::processEvents();
        checkSelection(3);
        action("Снять выделение")->click();
        click(viewport, firstCell);
        QTest::mouseClick(window.windowHandle(), Qt::LeftButton, Qt::ControlModifier, viewport->mapTo(&window, lastCell));
        checkSelection(2);
        int confirmations = 0;
        QTimer confirmation;
        QObject::connect(&confirmation, &QTimer::timeout, [&] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                confirmations += box->text().contains("Выбрано документов: 2") ? 1 : 10;
                box->button(QMessageBox::Yes)->click();
            }
        });
        confirmation.start(10);
        auto* grant = action("Разрешить выбранные");
        click(grant, grant->rect().center());
        confirmation.stop();
        waitUntil([&] { return !window.isBusy(); });
        require(confirmations == 1 && table->item(0, 4)->text() == "Разрешена отправка" &&
                table->item(1, 4)->text() == "Только локально" && table->item(2, 4)->text() == "Разрешена отправка",
                "one confirmation applies only to Ctrl-selected documents");
        auto* summary = window.findChild<QLabel*>("privacySummary");
        auto* provider = window.findChild<QComboBox*>("provider");
        require(summary && summary->text() == "Разрешено 2 из 3 документов", "mixed permissions summary");
        provider->setCurrentIndex(1);
        require(table->item(1, 4)->font().bold() && table->item(1, 1)->background().style() != Qt::NoBrush &&
                table->item(0, 1)->background().style() == Qt::NoBrush, "only closed rows highlighted");
        auto* closed = action("Выделить закрытые");
        allButton->click();
        click(closed, closed->rect().center());
        QCoreApplication::processEvents();
        checkSelection(1);
        require(table->selectionModel()->isRowSelected(1) && table->item(1, 4)->text() == "Только локально",
                "selecting closed documents replaces selection without granting permission");
        provider->setCurrentIndex(0);
        require(!table->item(1, 4)->font().bold() && table->item(1, 1)->background().style() == Qt::NoBrush,
                "local processing clears highlighting");
        allButton->click();
        action("Закрыть выбранные")->click();
        waitUntil([&] { return !window.isBusy(); });
        for (int i = 0; i < 3; ++i)
            require(table->item(i, 4)->text() == "Только локально", "batch revocation");
        auto* history = window.findChild<QListWidget*>("history");
        auto* answer = window.findChild<QTextEdit*>("answer");
        auto* citations = window.findChild<QListWidget*>("citations");
        auto* source = window.findChild<QTextEdit*>("source");
        window.askQuestion("Budget");
        window.askQuestion("Second click");
        waitUntil([&] { return !window.isBusy(); });
        require(history->count() == 1 && citations->count() > 0, "one completed question and citations");
        window.askQuestion("Budget");
        waitUntil([&] { return !window.isBusy(); });
        require(history->count() == 2 && history->currentRow() == 1 &&
                answer->toPlainText().contains("Ответ из кэша"), "new cached answer selected");
        require(generatorCalls == 1, "repeat must not call generator");
        citations->setCurrentRow(0);
        citations->itemClicked(citations->item(0));
        waitUntil([&] { return !window.isBusy(); });
        require(source->toPlainText().contains("Budget") && !source->extraSelections().empty(), "source highlighted");
        auto* openCopy = window.findChild<QPushButton*>("openCopy");
        require(openCopy && openCopy->isEnabled(), "verified copy is available");
        citationSource.fail = true;
        citations->itemClicked(citations->item(0));
        waitUntil([&] { return !window.isBusy(); });
        require(source->toPlainText().isEmpty() && source->extraSelections().empty() && !openCopy->isEnabled(),
                "failed citation must clear previous text, highlight and copy access");
        citationSource.fail = false;
        citations->itemClicked(citations->item(0));
        waitUntil([&] { return !window.isBusy(); });
        require(!source->toPlainText().isEmpty() && openCopy->isEnabled(), "valid citation restores copy access");
        citationSource.fail = true;
        openCopy->click();
        waitUntil([&] { return !window.isBusy(); });
        require(source->toPlainText().isEmpty() && source->extraSelections().empty() && !openCopy->isEnabled(),
                "failed copy revalidation must clear previous source");
        citationSource.fail = false;
        provider->setCurrentIndex(1);
        QTimer::singleShot(0, [] {
            auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (box) box->button(QMessageBox::Yes)->click();
        });
        window.askQuestion("Budget");
        waitUntil([&] { return !window.isBusy(); });
        require(history->count() == 2 && history->currentRow() == 1 && generatorCalls == 1,
                "remote refusal keeps the current entry");
        const auto refusal = results->item(results->count() - 1)->text();
        require(refusal.contains("Для библиотеки") && refusal.contains("Только локально (3)") &&
                refusal.contains("test.txt") && refusal.contains("protocol.pdf") && refusal.contains("register.docx"),
                "denial names the library restriction and each closed document");
        provider->setCurrentIndex(0);
        window.askQuestion("Budget cancel");
        waitUntil([&] { return generationEntered.load(); });
        require(!provider->isEnabled(), "mode cannot change while asking");
        cancel->click();
        waitUntil([&] { return !window.isBusy(); });
        require(history->count() == 2 && history->currentRow() == 1 && generatorCalls == 2,
                "cancelled generation keeps the current entry");
        QPushButton* saveKey = nullptr;
        QPushButton* removeKey = nullptr;
        for (auto* button : window.findChildren<QPushButton*>()) {
            if (button->text() == "Сохранить ключ") saveKey = button;
            if (button->text() == "Удалить ключ") removeKey = button;
        }
        require(saveKey && removeKey, "key controls");
        QTimer keyDialog;
        keyDialog.setInterval(10);
        bool russianConfirmation = false;
        QObject::connect(&keyDialog, &QTimer::timeout, &window, [&] {
            for (auto* widget : QApplication::topLevelWidgets()) {
                if (auto* box = qobject_cast<QInputDialog*>(widget); box && box->isVisible()) {
                    box->setTextValue("fixture-key");
                    box->accept();
                }
                if (auto* box = qobject_cast<QMessageBox*>(widget); box && box->isVisible()) {
                    russianConfirmation = box->button(QMessageBox::Yes)->text() == "Да" &&
                        box->button(QMessageBox::No)->text() == "Нет" &&
                        box->defaultButton() == box->button(QMessageBox::No) &&
                        box->escapeButton() == box->button(QMessageBox::No);
                    box->button(QMessageBox::Yes)->click();
                }
            }
        });
        provider->setCurrentIndex(provider->findData(static_cast<int>(rag::GuiProvider::OpenAI)));
        for (auto kind : {rag::GuiProvider::Grok, rag::GuiProvider::GroqCloud}) {
            expectedKeyOwner = kind;
            provider->setCurrentIndex(provider->findData(static_cast<int>(kind)));
            if (kind == rag::GuiProvider::GroqCloud) {
                auto* model = window.findChild<QLineEdit*>("groqModel");
                require(model && !model->isHidden() && model->text() == "openai/gpt-oss-120b", "GroqCloud model");
            }
            bool consent = false;
            QTimer::singleShot(0, [&] {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (!box) return;
                consent = box->text().contains(kind == rag::GuiProvider::Grok ? "xAI" : "GroqCloud") &&
                          box->defaultButton() == box->button(QMessageBox::No);
                box->button(QMessageBox::No)->click();
            });
            window.askQuestion("Budget");
            require(consent && !window.isBusy(), "switching recipients needs fresh consent");
            keyDialog.start();
            saveKey->click();
            removeKey->click();
            keyDialog.stop();
        }
        provider->setCurrentIndex(0);
        require(keyWrites == 2 && keyRemovals == 2 && generatorCalls == 2, "key settings perform no generation");
        require(russianConfirmation, "confirmation has Russian buttons with No as default and escape");
        history->setCurrentRow(0);
        window.askQuestion("Orion");
        history->setCurrentRow(0);
        waitUntil([&] { return !window.isBusy(); });
        require(history->count() == 3 && history->currentRow() == 2 &&
                answer->toPlainText().startsWith("Orion\n") && citations->count() > 0 &&
                citations->item(0)->text().startsWith("protocol.pdf"),
                "new question replaces an older entry in the answer and citation panels");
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
        bool contextExplained = false;
        QObject::connect(&confirm, &QTimer::timeout, &window, [&] {
            for (auto* widget : QApplication::topLevelWidgets()) {
                if (auto* box = qobject_cast<QMessageBox*>(widget); box && box->isVisible()) {
                    contextExplained = box->text().contains("модели передавали фрагменты") &&
                        box->text().contains("и ответов без ссылки на него");
                    box->button(QMessageBox::Yes)->click();
                }
            }
        });
        confirm.start();
        click(remove, remove->rect().center());
        waitUntil([&] { return !window.isBusy(); });
        confirm.stop();
        require(contextExplained, "deletion confirmation explains that uncited context is included");
        require(table->rowCount() == 2, "confirmed deletion removes the document");
        const int callsBeforeDenial = generatorCalls.load();
        QStringList extra;
        for (int i = 0; i < 5; ++i) {
            extra << root.filePath(QStringLiteral("private-%1.txt").arg(i));
            write(extra.last(), QByteArray::number(i) + " private document");
        }
        window.importFiles(extra);
        waitUntil([&] { return !window.isBusy(); });
        provider->setCurrentIndex(1);
        QTimer::singleShot(0, [] {
            if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                box->button(QMessageBox::Yes)->click();
        });
        window.askQuestion("Budget");
        waitUntil([&] { return !window.isBusy(); });
        const auto limited = results->item(results->count() - 1)->text();
        require(limited.contains("Только локально (7)") && limited.contains("ещё 2") &&
                !limited.contains(table->item(5, 1)->text()) && generatorCalls == callsBeforeDenial,
                "bounded denial list");
        closed->click();
        checkSelection(7);

        // A previous library in the selected folder already owns copies of both files.
        const auto shared = root.filePath("shared");
        require(root.mkdir("shared"), "create shared import folder");
        const auto original = QDir(shared).filePath("ТЗ — Север.txt");
        const auto previous = root.filePath("previous.txt");
        write(original, "Original project material");
        write(previous, "Only in the previous library");
        window.openPath(QDir(shared).filePath("previous.sqlite"), true);
        waitUntil([&] { return !window.isBusy(); });
        window.importFiles({original, previous});
        waitUntil([&] { return !window.isBusy(); });
        require(table->rowCount() == 2, "create managed copies");
        window.openPath(root.filePath("fresh.sqlite"), true);
        waitUntil([&] { return !window.isBusy(); });
        window.importFiles({}, shared);
        waitUntil([&] { return !window.isBusy(); });
        require(table->rowCount() == 1 && table->item(0, 1)->text() == "ТЗ — Север.txt",
                "folder import must preserve the original name and skip another library's copies");
        write(QDir(shared).filePath("sources/notes.txt"), "Ordinary nested document");
        window.importFiles({}, shared);
        waitUntil([&] { return !window.isBusy(); });
        require(table->rowCount() == 2 && table->item(1, 1)->text() == "notes.txt",
                "ordinary files in a folder named sources remain importable");
        std::cout << "Mixed folder, cancellation, persistence, update and confirmed deletion verified.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
