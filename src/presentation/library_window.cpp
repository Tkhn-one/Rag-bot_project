#include "rag/presentation/library_window.hpp"
#include "rag/presentation/cli.hpp"
#include <QApplication>
#include <QCloseEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QDirIterator>
#include <QMetaObject>
#include <QVariant>
#include <QComboBox>
#include <QLineEdit>
#include <QTextEdit>
#include <QTextCursor>
#include <QInputDialog>
#include <QDesktopServices>
#include <QUrl>
#include <QTabWidget>
#include <QSplitter>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolTip>
#include <algorithm>

namespace rag {
namespace {
const char* recipient(GuiProvider kind) {
    if (kind == GuiProvider::GroqCloud) return "GroqCloud (Groq)";
    return kind == GuiProvider::Grok ? "xAI" : "OpenAI";
}
QString errorText(AppError error, GuiProvider kind = GuiProvider::OpenAI) {
    const auto text = describeError(error, recipient(kind));
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}
QString policyText(DocumentPolicy policy) {
    return policy == DocumentPolicy::LocalOnly ? QStringLiteral("Только локально") : QStringLiteral("Разрешена отправка");
}
QString counts(ContextCounts c) {
    return QStringLiteral("История: %1; кэш: %2").arg(c.history).arg(c.cache);
}
std::filesystem::path pathOf(const QString& path) { return path.toStdWString(); }
bool confirm(QWidget* parent, const QString& title, const QString& message) {
    QMessageBox box(QMessageBox::Question, title, message, QMessageBox::Yes | QMessageBox::No, parent);
    box.setOption(QMessageBox::Option::DontUseNativeDialog);
    box.button(QMessageBox::Yes)->setText("Да");
    box.button(QMessageBox::No)->setText("Нет");
    box.setDefaultButton(QMessageBox::No);
    box.setEscapeButton(QMessageBox::No);
    return box.exec() == QMessageBox::Yes;
}

QString denialText(const RemoteAccess& access) {
    QStringList reasons;
    if (!access.libraryAllowed) reasons << "Для библиотеки включён режим «Только локально».";
    if (!access.closed.empty()) {
        constexpr std::size_t limit = 5;
        QStringList names;
        for (const auto& doc : access.closed) {
            if (names.size() == limit) break;
            names << QFileInfo(QString::fromStdString(doc.source)).fileName();
        }
        if (access.closed.size() > limit)
            names << QStringLiteral("ещё %1").arg(access.closed.size() - limit);
        reasons << QStringLiteral("Только локально (%1): %2.").arg(access.closed.size()).arg(names.join(", "));
    }
    return "Внешняя обработка запрещена. " + reasons.join(" ");
}

class DocumentTable final : public QTableWidget {
public:
    DocumentTable() : QTableWidget(0, 5) {
        viewport()->setMouseTracking(true);
        hoverTimer_.setSingleShot(true);
        hoverTimer_.setTimerType(Qt::PreciseTimer);
        hoverTimer_.setInterval(1000);
        connect(&hoverTimer_, &QTimer::timeout, this, [this] {
            if (hovered_.isValid()) {
                // Qt hides the tip 300 ms after the pointer leaves this rectangle.
                QToolTip::showText(hoverPosition_, hovered_.data(Qt::ToolTipRole).toString(),
                                   viewport(), visualRect(hovered_));
            }
        });
    }

protected:
    bool viewportEvent(QEvent* event) override {
        if (event->type() == QEvent::ToolTip) {
            event->ignore();
            return true;
        }
        if (event->type() == QEvent::MouseMove || event->type() == QEvent::Enter) {
            const auto* pointer = static_cast<QSinglePointEvent*>(event);
            hoverPosition_ = pointer->globalPosition().toPoint();
            const auto cell = indexAt(pointer->position().toPoint());
            if (cell != hovered_) {
                hoverTimer_.stop();
                hovered_ = cell;
                if (hovered_.isValid()) hoverTimer_.start();
            }
        } else if (event->type() == QEvent::Leave || event->type() == QEvent::Hide) {
            hoverTimer_.stop();
            hovered_ = QModelIndex{};
        }
        return QTableWidget::viewportEvent(event);
    }

private:
    QTimer hoverTimer_;
    QPersistentModelIndex hovered_;
    QPoint hoverPosition_;
};
}

LibraryWindow::LibraryWindow(OpenLibrary open, OpenEmbeddings embeddings, const IDocumentReader& reader,
                             IsLocalPath isLocal, GuiQuestionServices questions, GuiModelPaths models)
    : open_(std::move(open)), openEmbeddings_(std::move(embeddings)), isLocal_(std::move(isLocal)),
      questions_(std::move(questions)), reader_(reader), model_(std::move(models.embeddings)),
      localModel_(std::move(models.generator)) {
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
    privacySummary_ = new QLabel;
    privacySummary_->setObjectName("privacySummary");
    navigation->addWidget(privacySummary_);
    selectClosed_ = button(navigation, "Выделить закрытые", [this] {
        QItemSelection selection;
        for (const auto& doc : access_.closed) {
            const auto row = static_cast<int>(doc.index);
            selection.select(documents_->model()->index(row, 0), documents_->model()->index(row, 4));
        }
        documents_->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
        if (!selection.isEmpty()) documents_->scrollTo(selection.first().topLeft());
    }, true);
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
    update_ = button(actions, "Обновить", [this] { updateDocument(); }, true);
    remove_ = button(actions, "Удалить", [this] { removeDocument(); }, true);
    actions->addStretch();
    selectAll_ = button(actions, "Выделить все", [this] { documents_->selectAll(); }, true);
    clearSelection_ = button(actions, "Снять выделение", [this] { documents_->selectionModel()->clear(); }, true);
    selectionCount_ = new QLabel;
    selectionCount_->setObjectName("selectionCount");
    actions->addWidget(selectionCount_);
    layout->addLayout(actions);
    documents_ = new DocumentTable;
    documents_->setObjectName("documents");
    documents_->setHorizontalHeaderLabels({"ID", "Документ", "Фрагменты", "Статус", "Приватность"});
    documents_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    documents_->setSelectionBehavior(QAbstractItemView::SelectRows);
    documents_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    documents_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    documents_->setAlternatingRowColors(true);
    documents_->verticalHeader()->hide();
    layout->addWidget(documents_, 3);
    auto* privacy = new QHBoxLayout;
    button(privacy, "Разрешить библиотеку", [this] { changePrivacy(true, DocumentPolicy::AllowRemote); }, true);
    button(privacy, "Закрыть библиотеку", [this] { changePrivacy(true, DocumentPolicy::LocalOnly); }, true);
    allow_ = button(privacy, "Разрешить выбранные", [this] { changePrivacy(false, DocumentPolicy::AllowRemote); }, true);
    restrict_ = button(privacy, "Закрыть выбранные", [this] { changePrivacy(false, DocumentPolicy::LocalOnly); }, true);
    connect(documents_, &QTableWidget::itemSelectionChanged, this, &LibraryWindow::updateSelectionActions);
    layout->addLayout(privacy);
    auto* settings = new QHBoxLayout;
    provider_ = new QComboBox;
    provider_->setObjectName("provider");
    provider_->addItem("Тестовый поиск", static_cast<int>(GuiProvider::Mock));
    provider_->addItem("OpenAI API", static_cast<int>(GuiProvider::OpenAI));
    provider_->addItem("Grok (xAI)", static_cast<int>(GuiProvider::Grok));
    provider_->addItem("GroqCloud (Groq)", static_cast<int>(GuiProvider::GroqCloud));
    if (questions_.localAvailable) {
        provider_->addItem("Локальная Qwen3-4B", static_cast<int>(GuiProvider::Local));
        if (!localModel_.isEmpty()) provider_->setCurrentIndex(provider_->findData(static_cast<int>(GuiProvider::Local)));
    }
    settings->addWidget(provider_);
    remoteModel_ = new QLineEdit("gpt-5.4-mini-2026-03-17");
    remoteModel_->setPlaceholderText("ID модели OpenAI");
    settings->addWidget(remoteModel_, 1);
    grokModel_ = new QLineEdit("grok-4.7");
    grokModel_->setPlaceholderText("ID модели Grok (xAI)");
    settings->addWidget(grokModel_, 1);
    groqModel_ = new QLineEdit("openai/gpt-oss-120b");
    groqModel_->setObjectName("groqModel");
    groqModel_->setPlaceholderText("ID модели GroqCloud");
    settings->addWidget(groqModel_, 1);
    if (questions_.localAvailable) button(settings, "GGUF генератора", [this] {
        const auto path = QFileDialog::getOpenFileName(this, "Локальный генератор", {}, "GGUF (*.gguf)");
        if (!path.isEmpty()) { localModel_ = path; report("Генератор: " + QFileInfo(path).fileName()); }
    }, false);
    auto* save = button(settings, "Сохранить ключ", [this] {
        if (!questions_.saveKey) return;
        const auto kind = static_cast<GuiProvider>(provider_->currentData().toInt());
        bool accepted = false;
        auto key = QInputDialog::getText(this, recipient(kind), "API-ключ", QLineEdit::Password, {}, &accepted);
        if (!accepted || key.isEmpty()) return;
        auto secret = key.toStdWString();
        const auto result = questions_.saveKey(kind, secret);
        std::fill(secret.begin(), secret.end(), L'\0');
        key.fill(QChar(0));
        if (auto* error = std::get_if<AppError>(&result)) report(errorText(*error, kind));
        else report("Ключ сохранён в Windows Credential Manager.");
    }, false);
    auto* remove = button(settings, "Удалить ключ", [this] {
        const auto kind = static_cast<GuiProvider>(provider_->currentData().toInt());
        if (!questions_.removeKey || !confirm(this, recipient(kind), "Удалить сохранённый API-ключ?")) return;
        const auto result = questions_.removeKey(kind);
        if (auto* error = std::get_if<AppError>(&result)) report(errorText(*error, kind));
        else report("Ключ удалён.");
    }, false);
    const auto updateProvider = [this, save, remove] {
        const auto kind = static_cast<GuiProvider>(provider_->currentData().toInt());
        remoteModel_->setVisible(kind == GuiProvider::OpenAI);
        grokModel_->setVisible(kind == GuiProvider::Grok);
        groqModel_->setVisible(kind == GuiProvider::GroqCloud);
        save->setVisible(isRemote(kind));
        remove->setVisible(isRemote(kind));
        updatePrivacyHighlight();
    };
    connect(provider_, &QComboBox::currentIndexChanged, this, updateProvider);
    updateProvider();
    layout->addLayout(settings);
    auto* chat = new QHBoxLayout;
    question_ = new QLineEdit;
    question_->setObjectName("question");
    question_->setPlaceholderText("Задайте самостоятельный вопрос по библиотеке");
    chat->addWidget(question_, 1);
    auto* ask = button(chat, "Задать вопрос", [this] { askQuestion(question_->text()); }, true);
    ask->setProperty("primary", true);
    connect(question_, &QLineEdit::returnPressed, this, [this] { askQuestion(question_->text()); });
    layout->addLayout(chat);
    auto* splitter = new QSplitter(Qt::Horizontal);
    history_ = new QListWidget;
    history_->setObjectName("history");
    splitter->addWidget(history_);
    auto* answerPanel = new QWidget;
    auto* answerLayout = new QVBoxLayout(answerPanel);
    answer_ = new QTextEdit;
    answer_->setObjectName("answer");
    answer_->setReadOnly(true);
    answerLayout->addWidget(answer_);
    citations_ = new QListWidget;
    citations_->setObjectName("citations");
    answerLayout->addWidget(citations_);
    splitter->addWidget(answerPanel);
    auto* sourcePanel = new QWidget;
    auto* sourceLayout = new QVBoxLayout(sourcePanel);
    source_ = new QTextEdit;
    source_->setObjectName("source");
    source_->setReadOnly(true);
    source_->setPlaceholderText("Выберите цитату, чтобы открыть её источник");
    sourceLayout->addWidget(source_);
    openCopy_ = new QPushButton("Открыть сохранённую копию");
    openCopy_->setObjectName("openCopy");
    sourceLayout->addWidget(openCopy_);
    connect(openCopy_, &QPushButton::clicked, this, [this] {
        showSource(true);
    });
    splitter->addWidget(sourcePanel);
    splitter->setSizes({200, 400, 300});
    layout->addWidget(splitter, 4);
    connect(history_, &QListWidget::currentRowChanged, this, [this](int row) { showAnswer(row); });
    connect(citations_, &QListWidget::itemClicked, this, [this] { showSource(); });
    layout->addWidget(new QLabel("Ход обработки"));
    results_ = new QListWidget;
    results_->setObjectName("results");
    results_->setWordWrap(true);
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
    resize(1250, 880);
    setBusy(false);
    qApp->installEventFilter(this);
}

LibraryWindow::~LibraryWindow() {
    qApp->removeEventFilter(this);
    worker_.request_stop();
    if (worker_.joinable()) worker_.join();
}
void LibraryWindow::closeEvent(QCloseEvent* event) {
    if (!busy_) { event->accept(); return; }
    worker_.request_stop();
    report("Операция завершается. Закройте окно после её остановки.");
    event->ignore();
}
bool LibraryWindow::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::MouseButtonRelease) {
        const auto* widget = qobject_cast<QWidget*>(watched);
        if (widget && widget->window() == this) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const bool outsideTable = widget != documents_ && !documents_->isAncestorOf(widget);
            const bool emptyCell = widget == documents_->viewport() &&
                !documents_->indexAt(mouse->position().toPoint()).isValid();
            if ((outsideTable && widget != selectAll_ && widget != selectClosed_) || emptyCell) {
                // A document action reads the current selection in its clicked handler.
                QMetaObject::invokeMethod(this, [this] { documents_->selectionModel()->clear(); }, Qt::QueuedConnection);
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}
void LibraryWindow::updateSelectionActions() {
    const auto count = documents_->selectionModel()->selectedRows().size();
    selectionCount_->setText(QStringLiteral("Выбрано: %1").arg(count));
    const bool ready = opened_ && !busy_;
    selectAll_->setEnabled(ready && documents_->rowCount() > 0);
    selectClosed_->setEnabled(ready && !access_.closed.empty());
    clearSelection_->setEnabled(ready && count > 0);
    update_->setEnabled(ready && count == 1);
    remove_->setEnabled(ready && count == 1);
    allow_->setEnabled(ready && count > 0);
    restrict_->setEnabled(ready && count > 0);
}
void LibraryWindow::setBusy(bool busy) {
    busy_ = busy;
    for (auto* item : controls_) item->setEnabled(!busy);
    for (auto* item : libraryActions_) item->setEnabled(!busy && opened_);
    documents_->setEnabled(!busy);
    updateSelectionActions();
    cancel_->setEnabled(busy);
    provider_->setEnabled(!busy);
    remoteModel_->setEnabled(!busy);
    grokModel_->setEnabled(!busy);
    groqModel_->setEnabled(!busy);
    question_->setEnabled(!busy && opened_);
    history_->setEnabled(!busy);
    citations_->setEnabled(!busy);
    openCopy_->setEnabled(!busy && !verifiedCopy_.empty());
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
    access_ = {};
    privacySummary_->clear();
    documents_->setRowCount(0);
    refreshHistory({});
    policy_->setText(database_);
    start([](auto, auto&, auto&) {}, false, create);
}
void LibraryWindow::start(Work work, bool needsIndex, bool create, bool reloadHistory) {
    if (busy_ || database_.isEmpty()) return;
    setBusy(true);
    const auto db = pathOf(database_);
    const auto model = model_;
    worker_ = std::jthread([this, db, model, needsIndex, create, reloadHistory, work = std::move(work)](std::stop_token stop) {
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
                bool selectNewestAnswer = false;
                if (ready && !stop.stop_requested()) work(stop, session, selectNewestAnswer);
                auto snapshot = session.store->snapshot();
                if (auto* value = std::get_if<LibrarySnapshot>(&snapshot)) {
                    opened = true;
                    QMetaObject::invokeMethod(this, [this, value = std::move(*value)]() mutable { refresh(std::move(value)); }, Qt::QueuedConnection);
                } else log(errorText(std::get<AppError>(snapshot)));
                if (session.history && reloadHistory) {
                    auto history = session.history->history();
                    if (auto* entries = std::get_if<std::vector<HistoryEntry>>(&history))
                        QMetaObject::invokeMethod(this, [this, rows = std::move(*entries), selectNewestAnswer]() mutable {
                            refreshHistory(std::move(rows), selectNewestAnswer);
                        }, Qt::QueuedConnection);
                    else log(errorText(std::get<AppError>(history)));
                }
            }
        } catch (const std::exception& e) { log(QString::fromUtf8(e.what())); }
        if (stop.stop_requested()) log("Операция отменена.");
        QMetaObject::invokeMethod(this, [this, opened] { opened_ = opened; setBusy(false); }, Qt::QueuedConnection);
    });
}
void LibraryWindow::refresh(LibrarySnapshot snapshot) {
    documents_->selectionModel()->clear();
    access_ = assessRemoteAccess(snapshot);
    const auto total = snapshot.documents.size();
    privacySummary_->setText(QStringLiteral("Разрешено %1 из %2 документов").arg(total - access_.closed.size()).arg(total));
    policy_->setText(database_ + "  |  Библиотека: " + policyText(snapshot.policy) +
                     "  |  Ревизия " + QString::number(snapshot.revision.number));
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
        for (int column = 0; column < documents_->columnCount(); ++column) {
            auto* item = documents_->item(row, column);
            item->setToolTip(item->text());
        }
        ++row;
    }
    updatePrivacyHighlight();
}
void LibraryWindow::updatePrivacyHighlight() {
    const bool remote = isRemote(static_cast<GuiProvider>(provider_->currentData().toInt()));
    for (const auto& doc : access_.closed) {
        for (int column = 0; column < documents_->columnCount(); ++column) {
            auto* item = documents_->item(static_cast<int>(doc.index), column);
            item->setBackground(remote ? QBrush(QColor("#ffebce")) : QBrush{});
            auto font = item->font();
            font.setBold(remote && column == 4);
            item->setFont(font);
        }
    }
}
DocumentId LibraryWindow::selectedId() const {
    const auto rows = documents_->selectionModel()->selectedRows();
    return rows.size() == 1 ? static_cast<DocumentId>(rows.front().data(Qt::UserRole).toULongLong()) : 0;
}
void LibraryWindow::refreshHistory(std::vector<HistoryEntry> entries, bool selectNewest) {
    const int selected = history_->currentRow();
    entries_ = std::move(entries);
    const QSignalBlocker historySignals(history_);
    history_->clear();
    for (const auto& entry : entries_) {
        auto label = QString::fromStdString(entry.question);
        if (entry.answer.fromCache()) label += " [кэш]";
        if (entry.outdated) label += " [устарело]";
        history_->addItem(label);
    }
    const int newest = history_->count() - 1;
    const int row = selectNewest || selected < 0 ? newest : std::min(selected, newest);
    history_->setCurrentRow(row);
    showAnswer(row);
}
void LibraryWindow::showAnswer(int row) {
    answer_->clear();
    citations_->clear();
    source_->clear();
    verifiedCopy_.clear();
    openCopy_->setEnabled(false);
    if (row < 0 || static_cast<std::size_t>(row) >= entries_.size()) return;
    const auto& entry = entries_[row];
    QString content = QString::fromStdString(entry.question) + "\n\n";
    if (entry.answer.fromCache()) content += "[Ответ из кэша]\n";
    if (entry.outdated) content += "[Историческая ревизия]\n";
    if (entry.answer.status() == AnswerStatus::InsufficientEvidence) content += "Недостаточно подтверждений.";
    for (const auto& claim : entry.answer.claims()) {
        content += QString::fromStdString(claim.text) + "\n\n";
        const auto& citation = claim.citation;
        QString location = QString::fromStdString(citation.source());
        if (citation.page()) location += QStringLiteral(" · стр. %1").arg(*citation.page());
        if (citation.docx()) {
            const auto& anchor = citation.docx()->anchor;
            if (auto* paragraph = std::get_if<std::size_t>(&anchor))
                location += QStringLiteral(" · абзац %1").arg(*paragraph);
            else {
                const auto& cell = std::get<TableCell>(anchor);
                location += QStringLiteral(" · таблица %1, строка %2, ячейка %3").arg(cell.table).arg(cell.row).arg(cell.cell);
            }
        } else location += QStringLiteral(" · строка %1").arg(citation.line());
        auto* item = new QListWidgetItem(location, citations_);
        item->setToolTip(QString::fromStdString(citation.quote()));
    }
    answer_->setPlainText(content);
}
void LibraryWindow::askQuestion(QString text) {
    if (!opened_ || busy_ || !questions_.ask || text.trimmed().isEmpty()) return;
    const auto kind = static_cast<GuiProvider>(provider_->currentData().toInt());
    if (kind == GuiProvider::Local && localModel_.isEmpty()) { report("Выберите GGUF генератора."); return; }
    const auto* model = kind == GuiProvider::GroqCloud ? groqModel_ :
                        kind == GuiProvider::Grok ? grokModel_ : remoteModel_;
    QuestionSettings settings{kind, model->text().trimmed().toStdString(), pathOf(localModel_)};
    if (isRemote(kind)) {
        if (settings.remoteModel.empty()) { report("Укажите ID модели."); return; }
        if (!confirm(this, "Внешняя обработка",
                     QString("Разрешить отправку вопроса и фрагментов документов в %1? "
                             "При попадании в кэш отправки не будет.").arg(recipient(kind)))) return;
    }
    question_->clear();
    start([this, settings, text](auto stop, auto& session, bool& selectNewestAnswer) {
        RemoteAccess denial;
        const auto result = questions_.ask(session, settings, text.toStdString(), stop, denial);
        selectNewestAnswer = std::holds_alternative<Answer>(result);
        const auto message = std::holds_alternative<AppError>(result)
            ? (std::get<AppError>(result) == AppError::RemoteProcessingDenied
                   ? denialText(denial) : errorText(std::get<AppError>(result), settings.provider))
            : (std::get<Answer>(result).fromCache() ? QString("Ответ из кэша.") : QString("Вопрос обработан."));
        QMetaObject::invokeMethod(this, [this, message] { report(message); }, Qt::QueuedConnection);
    }, true);
}
void LibraryWindow::showSource(bool openFile) {
    const auto row = history_->currentRow(), cite = citations_->currentRow();
    if (busy_ || row < 0 || cite < 0 || static_cast<std::size_t>(row) >= entries_.size()) return;
    const auto& entry = entries_[row];
    if (static_cast<std::size_t>(cite) >= entry.answer.claims().size()) return;
    auto citation = entry.answer.claims()[cite].citation;
    auto revision = entry.revision;
    // A failed resolution must never leave the previous citation or copy available.
    source_->clear();
    source_->setExtraSelections({});
    verifiedCopy_.clear();
    openCopy_->setEnabled(false);
    start([this, citation, revision, openFile](auto, auto& session, auto&) {
        if (!session.sources) return;
        auto result = session.sources->resolveSource(revision, citation);
        if (auto* error = std::get_if<AppError>(&result)) {
            QMetaObject::invokeMethod(this, [this, message = errorText(*error)] { report(message); }, Qt::QueuedConnection);
            return;
        }
        auto resolved = std::get<CitationSource>(std::move(result));
        QMetaObject::invokeMethod(this, [this, resolved = std::move(resolved), openFile] {
            const auto block = QString::fromStdString(resolved.blockText);
            source_->setPlainText(block);
            const auto points = block.toUcs4();
            const auto offset = [&](std::size_t limit) {
                int position = 0;
                for (std::size_t i = 0; i < limit && i < static_cast<std::size_t>(points.size()); ++i)
                    position += points[static_cast<qsizetype>(i)] > 0xffff ? 2 : 1;
                return position;
            };
            QTextEdit::ExtraSelection highlight;
            highlight.cursor = source_->textCursor();
            highlight.cursor.setPosition(offset(resolved.highlight.first - 1));
            highlight.cursor.setPosition(offset(resolved.highlight.last), QTextCursor::KeepAnchor);
            highlight.format.setBackground(QColor("#ffdf86"));
            source_->setExtraSelections({highlight});
            verifiedCopy_ = resolved.copyPath;
            if (verifiedCopy_.empty()) report("Исходная копия недоступна; сохранён текст.");
            else if (openFile && isLocal_(verifiedCopy_))
                QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdWString(verifiedCopy_.wstring())));
        }, Qt::QueuedConnection);
    }, false, false, false);
}
void LibraryWindow::changePrivacy(bool library, DocumentPolicy policy) {
    std::vector<DocumentId> ids;
    if (!library) {
        for (const auto& row : documents_->selectionModel()->selectedRows())
            ids.push_back(static_cast<DocumentId>(row.data(Qt::UserRole).toULongLong()));
        if (ids.empty()) { report("Выберите документы."); return; }
    }
    if (policy == DocumentPolicy::AllowRemote && !confirm(this, "Приватность",
        library ? QStringLiteral("Разрешить внешнюю обработку библиотеки? Документы и получателя нужно подтвердить отдельно.")
                : QStringLiteral("Выбрано документов: %1. Разрешить внешнюю обработку их фрагментов? "
                                 "Получателя нужно подтвердить отдельно.").arg(ids.size()))) return;
    start([this, library, ids = std::move(ids), policy](auto, auto& session, auto&) {
        auto result = library ? session.store->setLibraryPolicy(policy) : session.store->setDocumentPolicies(ids, policy);
        const auto message = std::holds_alternative<AppError>(result) ? errorText(std::get<AppError>(result)) : policyText(policy);
        QMetaObject::invokeMethod(this, [this, message] { report(message); }, Qt::QueuedConnection);
    });
}
void LibraryWindow::importFiles(QStringList files, QString folder) {
    if (!opened_ || busy_ || (files.isEmpty() && folder.isEmpty())) return;
    start([this, files = std::move(files), folder](std::stop_token stop, LibrarySession& session, bool&) mutable {
        if (!folder.isEmpty()) {
            if (!isLocal_(pathOf(folder))) {
                QMetaObject::invokeMethod(this, [this] { report("Выберите папку на локальном диске."); }, Qt::QueuedConnection);
                return;
            }
            QDirIterator iter(folder, {"*.txt", "*.pdf", "*.docx"}, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (!stop.stop_requested() && iter.hasNext()) {
                const auto file = iter.next();
                if (!session.store->isManagedSourcePath(pathOf(file))) files.append(file);
            }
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
    start([this, id, file](auto stop, auto& session, auto&) {
        auto result = IndexingService(reader_, *session.store).update(id, pathOf(file), stop);
        const auto* error = std::get_if<AppError>(&result);
        const auto message = error ? errorText(*error) : QStringLiteral("Обновлено. Активный ID: %1").arg(std::get<ImportReport>(result).documentId);
        QMetaObject::invokeMethod(this, [this, message] { report(message); }, Qt::QueuedConnection);
    }, true);
}
void LibraryWindow::removeDocument() {
    const auto id = selectedId();
    if (!id) { report("Выберите документ."); return; }
    start([this, id](auto stop, auto& session, auto&) {
        auto plan = session.store->deletionPlan(id);
        if (auto* error = std::get_if<AppError>(&plan)) {
            QMetaObject::invokeMethod(this, [this, message = errorText(*error)] { report(message); }, Qt::QueuedConnection);
            return;
        }
        const auto preview = std::get<DeletionPlan>(plan);
        bool confirmed = false;
        const bool unknown = preview.unknown.history || preview.unknown.cache;
        QMetaObject::invokeMethod(this, [this, preview, unknown, &confirmed] {
            const auto message = unknown
                ? "Удаление заблокировано. Записи с неизвестным контекстом: " + counts(preview.unknown) +
                      "\nОчистить эти записи отдельно?"
                : "Удалить все версии выбранного документа?\n\n"
                  "Из истории и кэша также будут удалены записи, для которых модели передавали фрагменты этого "
                  "документа. Это касается и ответов без ссылки на него.\n\n" + counts(preview.linked);
            confirmed = confirm(this, "Подтверждение", message);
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
