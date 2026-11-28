#include "rag/presentation/library_window.hpp"
#include "rag/presentation/cli.hpp"
#include <QCloseEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QDirIterator>
#include <QMetaObject>
#include <QVariant>
#include <algorithm>

namespace rag {
namespace {
QString errorText(AppError error) {
    const auto text = describeError(error);
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}
QString policyText(DocumentPolicy policy) {
    return policy == DocumentPolicy::LocalOnly ? QStringLiteral("Только локально") : QStringLiteral("Разрешена отправка");
}
QString counts(ContextCounts c) {
    return QStringLiteral("История: %1; кэш: %2").arg(c.history).arg(c.cache);
}
std::filesystem::path pathOf(const QString& path) { return path.toStdWString(); }
}

LibraryWindow::LibraryWindow(OpenLibrary open, OpenEmbeddings embeddings, const IDocumentReader& reader,
                             IsLocalPath isLocal)
    : open_(std::move(open)), openEmbeddings_(std::move(embeddings)), isLocal_(std::move(isLocal)), reader_(reader) {
    setWindowTitle("RagBot — Библиотека");
    resize(1040, 700);
    setMinimumSize(760, 500);
    setStyleSheet(R"(
        QMainWindow { background: #f5f7fb; color: #182239; }
        QLabel { color: #27354d; }
        QPushButton { background: white; border: 1px solid #cbd3e1; border-radius: 6px;
                      padding: 6px 12px; color: #27354d; }
        QPushButton:hover { background: #e8eef9; border-color: #6687b8; }
        QPushButton:disabled { color: #98a1b1; background: #edf0f5; }
        QPushButton[primary="true"] { background: #315caa; color: white; border-color: #315caa; }
        QPushButton[primary="true"]:disabled { background: #d5dbe7; color: #8994a7; }
        QTableWidget, QListWidget { background: white; border: 1px solid #d4dce9;
                                   border-radius: 5px; color: #182239; }
        QTableWidget { alternate-background-color: #f3f6fb; gridline-color: #edf0f5; }
        QHeaderView::section { background: #e8edf6; color: #27354d; padding: 8px; border: 0; }
        QProgressBar { background: #e5eaf4; border: 0; border-radius: 5px; text-align: center; }
        QProgressBar::chunk { background: #315caa; border-radius: 5px; }
    )");
    auto* central = new QWidget(this);
    auto* layout = new QVBoxLayout(central);
    layout->setContentsMargins(24, 24, 24, 24);
    layout->setSpacing(12);
    title_ = new QLabel("Библиотека документов");
    title_->setStyleSheet("font-size: 23px; font-weight: 600;");
    layout->addWidget(title_);
    policy_ = new QLabel("Откройте или создайте библиотеку.");
    policy_->setWordWrap(true);
    layout->addWidget(policy_);
    auto* navigation = new QHBoxLayout;
    auto button = [&](QHBoxLayout* row, const QString& text, auto action, bool requiresLibrary) {
        auto* item = new QPushButton(text);
        item->setMinimumHeight(34);
        row->addWidget(item);
        connect(item, &QPushButton::clicked, this, action);
        controls_.append(item);
        if (requiresLibrary) libraryActions_.append(item);
        return item;
    };
    button(navigation, "Создать", [this] { chooseLibrary(true); }, false);
    button(navigation, "Открыть", [this] { chooseLibrary(false); }, false);
    button(navigation, "Модель эмбеддингов", [this] {
        const auto selected = QFileDialog::getOpenFileName(this, "Локальная модель", {}, "GGUF (*.gguf)");
        if (!selected.isEmpty()) {
            model_ = selected;
            report("Модель: " + QFileInfo(model_).fileName());
        }
    }, false);
    navigation->addStretch();
    layout->addLayout(navigation);
    auto* actions = new QHBoxLayout;
    auto* importButton = button(actions, "Добавить файлы", [this] {
        importFiles(QFileDialog::getOpenFileNames(this, "Документы", {}, "Документы (*.txt *.pdf *.docx)"));
    }, true);
    importButton->setProperty("primary", true);
    button(actions, "Добавить папку", [this] {
        const auto folder = QFileDialog::getExistingDirectory(this, "Папка документов");
        if (!folder.isEmpty()) importFiles({}, folder);
    }, true);
    button(actions, "Обновить", [this] { updateDocument(); }, true);
    button(actions, "Удалить", [this] { removeDocument(); }, true);
    actions->addStretch();
    layout->addLayout(actions);
    documents_ = new QTableWidget(0, 5);
    documents_->setObjectName("documents");
    documents_->setHorizontalHeaderLabels({"ID", "Документ", "Фрагменты", "Статус", "Приватность"});
    documents_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    documents_->setSelectionBehavior(QAbstractItemView::SelectRows);
    documents_->setSelectionMode(QAbstractItemView::SingleSelection);
    documents_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    documents_->setAlternatingRowColors(true);
    documents_->verticalHeader()->hide();
    layout->addWidget(documents_, 3);
    layout->addWidget(new QLabel("Ход обработки"));
    results_ = new QListWidget;
    results_->setObjectName("results");
    layout->addWidget(results_, 1);
    auto* status = new QHBoxLayout;
    progress_ = new QProgressBar;
    progress_->setRange(0, 1);
    progress_->setValue(0);
    status->addWidget(progress_, 1);
    cancel_ = new QPushButton("Отменить");
    cancel_->setObjectName("cancelOperation");
    connect(cancel_, &QPushButton::clicked, this, [this] {
        worker_.request_stop();
        cancel_->setEnabled(false);
        report("Запрошена отмена. Ожидание безопасной остановки…");
    });
    status->addWidget(cancel_);
    layout->addLayout(status);
    setCentralWidget(central);
    setBusy(false);
}

LibraryWindow::~LibraryWindow() {
    worker_.request_stop();
    if (worker_.joinable()) worker_.join();
}
void LibraryWindow::closeEvent(QCloseEvent* event) {
    if (!busy_) { event->accept(); return; }
    worker_.request_stop();
    report("Операция завершается. Закройте окно после её остановки.");
    event->ignore();
}
void LibraryWindow::setBusy(bool busy) {
    busy_ = busy;
    for (auto* item : controls_) item->setEnabled(!busy);
    for (auto* item : libraryActions_) item->setEnabled(!busy && opened_);
    cancel_->setEnabled(busy);
    if (busy) progress_->setRange(0, 0);
    else if (progress_->maximum() == 0) {
        progress_->setRange(0, 1);
        progress_->setValue(0);
    }
}
void LibraryWindow::report(QString text) {
    results_->addItem(std::move(text));
    results_->scrollToBottom();
}
void LibraryWindow::chooseLibrary(bool create) {
    QString selected = create ? QFileDialog::getSaveFileName(this, "Создать библиотеку", {}, "SQLite (*.sqlite)")
                              : QFileDialog::getOpenFileName(this, "Открыть библиотеку", {}, "SQLite (*.sqlite *.db)");
    openPath(selected, create);
}
void LibraryWindow::openPath(QString selected, bool create) {
    if (busy_ || selected.isEmpty()) return;
    if (create && QFileInfo::exists(selected)) { report("Выберите новый файл базы или откройте существующий."); return; }
    database_ = selected;
    opened_ = false;
    documents_->setRowCount(0);
    policy_->setText(database_);
    start([](auto, auto&) {}, false, create);
}
void LibraryWindow::start(Work work, bool needsIndex, bool create) {
    if (busy_ || database_.isEmpty()) return;
    setBusy(true);
    const auto db = pathOf(database_);
    const auto model = model_;
    worker_ = std::jthread([this, db, model, needsIndex, create, work = std::move(work)](std::stop_token stop) {
        const auto log = [this](QString text) {
            QMetaObject::invokeMethod(this, [this, text] { report(text); }, Qt::QueuedConnection);
        };
        bool opened = false;
        try {
            auto result = open_(db, create);
            if (auto* openError = std::get_if<AppError>(&result)) log(errorText(*openError));
            else {
                auto session = std::get<LibrarySession>(std::move(result));
                bool ready = true;
                if (needsIndex && !model.isEmpty() && !stop.stop_requested()) {
                    auto loaded = openEmbeddings_(pathOf(model));
                    if (auto* error = std::get_if<AppError>(&loaded)) { log(errorText(*error)); ready = false; }
                    else session.embeddings = std::get<std::unique_ptr<IEmbeddingProvider>>(std::move(loaded));
                }
                if (ready && needsIndex && !stop.stop_requested()) {
                    auto configured = session.configure(session.embeddings.get());
                    if (auto* error = std::get_if<AppError>(&configured)) { log(errorText(*error)); ready = false; }
                }
                if (ready && !stop.stop_requested()) work(stop, session);
                auto snapshot = session.store->snapshot();
                if (auto* value = std::get_if<LibrarySnapshot>(&snapshot)) {
                    opened = true;
                    QMetaObject::invokeMethod(this, [this, value = std::move(*value)]() mutable { refresh(std::move(value)); }, Qt::QueuedConnection);
                } else log(errorText(std::get<AppError>(snapshot)));
            }
        } catch (const std::exception& e) { log(QString::fromUtf8(e.what())); }
        if (stop.stop_requested()) log("Операция отменена.");
        QMetaObject::invokeMethod(this, [this, opened] { opened_ = opened; setBusy(false); }, Qt::QueuedConnection);
    });
}
void LibraryWindow::refresh(LibrarySnapshot snapshot) {
    policy_->setText(database_ + "  |  " + policyText(snapshot.policy) + "  |  Ревизия " + QString::number(snapshot.revision.number));
    documents_->setRowCount(static_cast<int>(snapshot.documents.size()));
    int row = 0;
    for (const auto& doc : snapshot.documents) {
        auto* id = new QTableWidgetItem(QString::number(doc.id()));
        id->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(doc.id()));
        documents_->setItem(row, 0, id);
        documents_->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(doc.source())));
        documents_->setItem(row, 2, new QTableWidgetItem(QString::number(doc.chunks().size())));
        documents_->setItem(row, 3, new QTableWidgetItem("Индексирован"));
        documents_->setItem(row, 4, new QTableWidgetItem(policyText(doc.policy())));
        ++row;
    }
}
DocumentId LibraryWindow::selectedId() const {
    const auto* item = documents_->item(documents_->currentRow(), 0);
    return item ? static_cast<DocumentId>(item->data(Qt::UserRole).toULongLong()) : 0;
}
void LibraryWindow::importFiles(QStringList files, QString folder) {
    if (!opened_ || busy_ || (files.isEmpty() && folder.isEmpty())) return;
    start([this, files = std::move(files), folder](std::stop_token stop, LibrarySession& session) mutable {
        if (!folder.isEmpty()) {
            if (!isLocal_(pathOf(folder))) {
                QMetaObject::invokeMethod(this, [this] { report("Выберите папку на локальном диске."); }, Qt::QueuedConnection);
                return;
            }
            QDirIterator iter(folder, {"*.txt", "*.pdf", "*.docx"}, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (!stop.stop_requested() && iter.hasNext()) files.append(iter.next());
        }
        files.removeDuplicates();
        std::sort(files.begin(), files.end());
        IndexingService index(reader_, *session.store);
        int completed = 0;
        for (const auto& file : files) {
            if (stop.stop_requested()) break;
            QMetaObject::invokeMethod(this, [this, file] { report("Обработка: " + QFileInfo(file).fileName()); }, Qt::QueuedConnection);
            auto result = index.import(pathOf(file), stop);
            auto* error = std::get_if<AppError>(&result);
            QString status = error ? errorText(*error) : QStringLiteral("Готово: %1 фрагментов").arg(std::get<ImportReport>(result).chunks);
            if (!error) {
                const auto& imported = std::get<ImportReport>(result);
                if (imported.incomplete) status += " (частичное извлечение)";
                if (!imported.pagesWithoutText.empty())
                    status += QStringLiteral("; страниц без текста: %1").arg(imported.pagesWithoutText.size());
            }
            ++completed;
            QMetaObject::invokeMethod(this, [this, file, status, completed, total = files.size()] {
                report(QFileInfo(file).fileName() + " — " + status);
                progress_->setRange(0, static_cast<int>(total));
                progress_->setValue(completed);
            }, Qt::QueuedConnection);
        }
    }, true);
}
void LibraryWindow::updateDocument() {
    const auto id = selectedId();
    if (!id) { report("Выберите документ."); return; }
    const auto file = QFileDialog::getOpenFileName(this, "Новая версия", {}, "Документы (*.txt *.pdf *.docx)");
    replacePath(id, file);
}
void LibraryWindow::replacePath(DocumentId id, QString file) {
    if (!opened_ || busy_ || !id || file.isEmpty()) return;
    start([this, id, file](auto stop, auto& session) {
        auto result = IndexingService(reader_, *session.store).update(id, pathOf(file), stop);
        const auto* error = std::get_if<AppError>(&result);
        const auto message = error ? errorText(*error) : QStringLiteral("Обновлено. Активный ID: %1").arg(std::get<ImportReport>(result).documentId);
        QMetaObject::invokeMethod(this, [this, message] { report(message); }, Qt::QueuedConnection);
    }, true);
}
void LibraryWindow::removeDocument() {
    const auto id = selectedId();
    if (!id) { report("Выберите документ."); return; }
    start([this, id](auto stop, auto& session) {
        auto plan = session.store->deletionPlan(id);
        if (auto* error = std::get_if<AppError>(&plan)) {
            QMetaObject::invokeMethod(this, [this, message = errorText(*error)] { report(message); }, Qt::QueuedConnection);
            return;
        }
        const auto preview = std::get<DeletionPlan>(plan);
        bool confirmed = false;
        const bool unknown = preview.unknown.history || preview.unknown.cache;
        QMetaObject::invokeMethod(this, [this, preview, unknown, &confirmed] {
            const auto message = unknown ? "Удаление заблокировано. Записи с неизвестным контекстом: " + counts(preview.unknown) + "\nОчистить эти записи отдельно?"
                                         : "Удалить все версии документа и связанные ответы?\n" + counts(preview.linked);
            confirmed = QMessageBox::question(this, "Подтверждение", message, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
        }, Qt::BlockingQueuedConnection);
        if (!confirmed || stop.stop_requested()) return;
        QString message;
        if (unknown) {
            auto result = session.store->clearUnknownContext();
            if (auto* error = std::get_if<AppError>(&result)) message = errorText(*error);
            else message = "Старые записи очищены. Для удаления документа повторите действие.";
        } else {
            auto result = session.store->deleteDocument(id);
            if (auto* error = std::get_if<AppError>(&result)) message = errorText(*error);
            else {
                const auto removed = std::get<DeletionReport>(result);
                message = removed.removed ? "Документ удалён." : "Удаление заблокировано: " + counts(removed.unknown);
                if (removed.pendingCopies) message += " Очистка занятых файлов повторится при открытии базы.";
            }
        }
        QMetaObject::invokeMethod(this, [this, message] { report(message); }, Qt::QueuedConnection);
    });
}
}
