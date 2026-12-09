#include "gui/MainWindow.h"
#include "gui/DeviceListWidget.h"
#include "gui/HistoryView.h"
#include "gui/TransferPanel.h"
#include "core/Crypto.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

#include <algorithm>

using namespace lsx::transfer;
namespace fs = std::filesystem;

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent), configPath_(Settings::configPath()), settings_(Settings::load(configPath_))
{
    setWindowTitle(tr("lsx-transfer · 局域网互传"));
    setWindowIcon(style()->standardIcon(QStyle::SP_DriveNetIcon));
    resize(920, 560);
    setMinimumSize(620, 375);
    setAcceptDrops(true);
    auto* toolbar = addToolBar(tr("操作"));
    toolbar->setMovable(false);
    toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    auto* refresh = toolbar->addAction(style()->standardIcon(QStyle::SP_BrowserReload), tr("刷新设备"));
    filesAction_ = toolbar->addAction(style()->standardIcon(QStyle::SP_FileIcon), tr("发送文件"));
    clipboardAction_ = toolbar->addAction(style()->standardIcon(QStyle::SP_DialogApplyButton), tr("发送剪贴板"));
    toolbar->addSeparator();
    auto* settings = toolbar->addAction(style()->standardIcon(QStyle::SP_FileDialogDetailedView), tr("设置"));
    connect(refresh, &QAction::triggered, this, [this] {
        devices_->clearDevices();
        discovery_.announceNow();
        updateActions();
    });
    connect(filesAction_, &QAction::triggered, this, &MainWindow::chooseFiles);
    connect(clipboardAction_, &QAction::triggered, this, &MainWindow::sendClipboard);
    connect(settings, &QAction::triggered, this, &MainWindow::editSettings);

    auto* content = new QWidget(this);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(14, 12, 14, 14);
    auto* splitter = new QSplitter(Qt::Horizontal, content);
    auto* devicePane = new QWidget(splitter);
    auto* deviceLayout = new QVBoxLayout(devicePane);
    deviceLayout->setContentsMargins(0, 0, 10, 0);
    auto* heading = new QLabel(tr("局域网设备"), devicePane);
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    deviceLayout->addWidget(heading);
    devices_ = new DeviceListWidget(devicePane);
    devices_->setMinimumWidth(185);
    deviceLayout->addWidget(devices_);

    auto* tabs = new QTabWidget(splitter);
    transfers_ = new TransferPanel(tabs);
    historyView_ = new HistoryView(tabs);
    tabs->addTab(transfers_, tr("传输队列"));
    tabs->addTab(historyView_, tr("历史记录"));
    splitter->addWidget(devicePane);
    splitter->addWidget(tabs);
    splitter->setSizes({235, 650});
    splitter->setStretchFactor(1, 1);
    splitter->setChildrenCollapsible(false);
    layout->addWidget(splitter);
    setCentralWidget(content);
    connect(devices_, &QListWidget::itemSelectionChanged, this, &MainWindow::updateActions);
    connect(devices_, &QListWidget::itemDoubleClicked, this, [this] { chooseFiles(); });
    connect(tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (index == 1) updateHistory();
    });

    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        tray_ = new QSystemTrayIcon(windowIcon(), this);
        tray_->setToolTip(windowTitle());
        connect(tray_, &QSystemTrayIcon::activated, this, [this](auto reason) {
            if (reason == QSystemTrayIcon::Trigger) {
                showNormal();
                raise();
                activateWindow();
            }
        });
        tray_->show();
    }

    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        devices_->removeExpired();
        auto it = outgoing_.begin();
        while (it != outgoing_.end()) {
            if (!*it->done) {
                ++it;
                continue;
            }
            it->thread.join();
            it = outgoing_.erase(it);
        }
        updateActions();
    });
    timer->start(500);
    try {
        startServices();
    } catch (const std::exception& error) {
        alert(QString::fromUtf8(error.what()));
        updateActions();
    }
}

MainWindow::~MainWindow() { stopServices(); }

void MainWindow::startServices()
{
    stopping_ = false;
    serviceToken_ = std::make_shared<std::atomic<bool>>(true);
    const auto token = serviceToken_;
    history_ = std::make_shared<History>(settings_.history_path);
    updateHistory();
    if (!settings_.transfer.key.empty()) {
        TransferCallbacks callbacks;
        callbacks.accept = [this, automatic = settings_.auto_accept](const ReceiveRequest& request) {
            return !stopping_ && (automatic || acceptRequest(request));
        };
        callbacks.progress = [this, token](const TransferRecord& record, std::uint64_t bytes) {
            QMetaObject::invokeMethod(this, [this, token, record, bytes] {
                if (*token) transfers_->updateTransfer(record, bytes);
            }, Qt::QueuedConnection);
        };
        callbacks.finished = [this, token, history = history_](const TransferRecord& record) {
            QString dbError;
            try {
                history->add(record);
            } catch (const std::exception& error) {
                dbError = QString::fromUtf8(error.what());
            }
            QMetaObject::invokeMethod(this, [this, token, record, dbError] {
                if (!*token) return;
                transfers_->complete(record);
                updateHistory();
                if (!dbError.isEmpty()) alert(tr("历史记录写入失败 · %1").arg(dbError));
                else if (!record.error.empty() && record.status != "ok")
                    alert(QString::fromStdString(record.error));
                else alert(tr("传输完成 · %1").arg(QString::fromStdString(record.peer_name)));
            }, Qt::QueuedConnection);
        };
        callbacks.clipboard = [this, token](const DeviceInfo&, const std::string& text) {
            auto applied = std::make_shared<std::promise<bool>>();
            auto ready = applied->get_future();
            QMetaObject::invokeMethod(this, [token, text, applied] {
                if (*token) QApplication::clipboard()->setText(QString::fromStdString(text));
                applied->set_value(*token);
            }, Qt::QueuedConnection);
            while (*token) {
                if (ready.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready) {
                    if (ready.get()) return;
                    break;
                }
            }
            throw std::runtime_error("接收服务已停止，剪贴板尚未写入");
        };
        auto manager = std::make_unique<TransferManager>(settings_.device, settings_.transfer, callbacks);
        manager->listen(settings_.destination);
        manager_ = std::move(manager);
        try {
            discovery_.start(settings_.device, [this, token](const DeviceInfo& device) {
                QMetaObject::invokeMethod(this, [this, token, device] {
                    if (!*token) return;
                    devices_->found(device);
                    updateActions();
                }, Qt::QueuedConnection);
            });
        } catch (const std::exception& error) {
            alert(QString::fromUtf8(error.what()));
        }
    }
    updateActions();
}

void MainWindow::stopServices()
{
    if (serviceToken_) *serviceToken_ = false;
    stopping_ = true;
    for (auto* dialog : findChildren<QMessageBox*>("incomingRequest")) dialog->reject();
    discovery_.stop();
    if (manager_) manager_->stop();
    for (auto& work : outgoing_) work.thread.join();
    outgoing_.clear();
    manager_.reset();
    devices_->clearDevices();
}

void MainWindow::editSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("设备设置"));
    auto* form = new QFormLayout(&dialog);
    auto* name = new QLineEdit(QString::fromStdString(settings_.device.name), &dialog);
    auto* port = new QSpinBox(&dialog);
    port->setRange(1, 65535);
    port->setValue(settings_.device.tcp_port);
    auto* destination = new QLineEdit(QString::fromStdString(settings_.destination.u8string()), &dialog);
    auto* browse = new QPushButton(tr("选择目录"), &dialog);
    auto* destinationRow = new QHBoxLayout;
    destinationRow->addWidget(destination);
    destinationRow->addWidget(browse);
    connect(browse, &QPushButton::clicked, &dialog, [&dialog, destination] {
        auto path = QFileDialog::getExistingDirectory(&dialog, QObject::tr("接收目录"), destination->text());
        if (!path.isEmpty()) destination->setText(path);
    });

    auto* key = new QLineEdit(QString::fromStdString(keyToBase64(settings_.transfer.key)), &dialog);
    key->setEchoMode(QLineEdit::Password);
    auto* show = new QCheckBox(tr("显示"), &dialog);
    auto* generate = new QPushButton(tr("生成"), &dialog);
    auto* copy = new QPushButton(tr("复制"), &dialog);
    auto* keyRow = new QHBoxLayout;
    keyRow->addWidget(key);
    keyRow->addWidget(show);
    keyRow->addWidget(generate);
    keyRow->addWidget(copy);
    connect(show, &QCheckBox::toggled, &dialog, [key](bool checked) {
        key->setEchoMode(checked ? QLineEdit::Normal : QLineEdit::Password);
    });
    connect(generate, &QPushButton::clicked, &dialog, [key, &dialog] {
        try {
            key->setText(QString::fromStdString(keyToBase64(randomBytes(32))));
        } catch (const std::exception& error) {
            QMessageBox::warning(&dialog, QObject::tr("密钥生成失败"), QString::fromUtf8(error.what()));
        }
    });
    connect(copy, &QPushButton::clicked, &dialog, [key] { QApplication::clipboard()->setText(key->text()); });
    auto* automatic = new QCheckBox(tr("自动接收共享密钥已验证的设备"), &dialog);
    automatic->setChecked(settings_.auto_accept);
    auto* encrypt = new QCheckBox(tr("加密文件和剪贴板"), &dialog);
    encrypt->setChecked(settings_.transfer.encrypt);

    auto* compression = new QComboBox(&dialog);
    compression->addItems({"Deflate", "Gzip"});
    compression->setCurrentIndex(settings_.transfer.gzip ? 1 : 0);
    form->addRow(tr("设备名"), name);
    form->addRow(tr("TCP 端口"), port);
    form->addRow(tr("接收目录"), destinationRow);
    form->addRow(tr("共享密钥"), keyRow);
    form->addRow(new QLabel(tr("请通过可信渠道将同一密钥填入另一台设备的设置。"), &dialog));
    form->addRow(tr("接收"), automatic);
    form->addRow(tr("数据保护"), encrypt);
    form->addRow(tr("压缩格式"), compression);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        try {
            if (!outgoing_.empty() || (manager_ && manager_->receiving()))
                throw std::runtime_error("请等待当前传输结束后再修改设置");
            Settings next = settings_;
            next.device.name = name->text().trimmed().toStdString();
            next.device.tcp_port = static_cast<std::uint16_t>(port->value());
            next.destination = fs::u8path(destination->text().trimmed().toStdString());
            const auto value = key->text().trimmed().toStdString();
            next.transfer.key = value.empty() ? Bytes{} : keyFromBase64(value);
            next.auto_accept = automatic->isChecked();
            next.transfer.encrypt = encrypt->isChecked();
            next.transfer.gzip = compression->currentIndex() == 1;
            const auto previous = settings_;
            stopServices();
            settings_ = std::move(next);
            try {
                startServices();
                settings_.save(configPath_);
            } catch (...) {
                stopServices();
                settings_ = previous;
                try {
                    startServices();
                } catch (const std::exception& rollbackError) {
                    alert(QString::fromUtf8(rollbackError.what()));
                    updateActions();
                }
                throw;
            }
            dialog.accept();
        } catch (const std::exception& error) {
            QMessageBox::warning(&dialog, tr("无法保存设置"), QString::fromUtf8(error.what()));
        }
    });
    dialog.resize(720, dialog.sizeHint().height());
    dialog.exec();
}

void MainWindow::chooseFiles()
{
    if (!devices_->selectedDevice() || !manager_) return;
    sendFiles(QFileDialog::getOpenFileNames(this, tr("选择要发送的文件")));
}

void MainWindow::sendFiles(const QStringList& paths)
{
    const auto device = devices_->selectedDevice();
    if (!device || paths.isEmpty()) return;
    std::vector<fs::path> files;
    for (const auto& file : paths) files.push_back(fs::u8path(file.toStdString()));
    enqueue([this, device = *device, files = std::move(files)](const TransferManager& manager) {
        manager.sendFiles(device, files, &stopping_);
    });
}

void MainWindow::sendClipboard()
{
    const auto device = devices_->selectedDevice();
    if (!device) return;
    const auto text = QApplication::clipboard()->text().toStdString();
    enqueue([this, device = *device, text](const TransferManager& manager) {
        manager.sendClipboard(device, text, &stopping_);
    });
}

void MainWindow::enqueue(std::function<void(const TransferManager&)> work)
{
    if (!manager_ || outgoing_.size() >= settings_.transfer.max_parallel) return;
    auto done = std::make_shared<std::atomic<bool>>(false);
    try {
        outgoing_.reserve(settings_.transfer.max_parallel);
        outgoing_.push_back({done, std::thread([this, done, work = std::move(work)] {
            try {
                work(*manager_);
            } catch (const std::exception& error) {
                const auto message = QString::fromUtf8(error.what());
                QMetaObject::invokeMethod(this, [this, message] { alert(message); }, Qt::QueuedConnection);
            }
            *done = true;
        })});
    } catch (const std::exception& error) {
        alert(QString::fromUtf8(error.what()));
    }
    updateActions();
}

void MainWindow::updateActions()
{
    const bool canSend = manager_ && devices_->selectedDevice() &&
                         outgoing_.size() < settings_.transfer.max_parallel;
    filesAction_->setEnabled(canSend);
    clipboardAction_->setEnabled(canSend);
    auto* bar = statusBar();
    auto* summary = bar->findChild<QLabel*>("connectionStatus");
    if (!summary) {
        summary = new QLabel(bar);
        summary->setObjectName("connectionStatus");
        bar->addPermanentWidget(summary);
    }
    if (settings_.transfer.key.empty()) {
        summary->setText(tr("请在设置中配置共享密钥"));
    } else if (manager_) {
        summary->setText(tr("已发现 %1 台设备 · TCP %2").arg(devices_->count()).arg(manager_->port()));
    } else {
        summary->setText(tr("接收服务离线"));
    }
}

void MainWindow::updateHistory()
{
    if (!history_) return;
    try {
        historyView_->updateHistory(*history_);
    } catch (const std::exception& error) {
        alert(QString::fromUtf8(error.what()));
    }
}

void MainWindow::alert(const QString& message)
{
    statusBar()->showMessage(message, 10000);
    if (tray_ && QSystemTrayIcon::supportsMessages()) tray_->showMessage(tr("lsx-transfer"), message);
}

bool MainWindow::acceptRequest(const ReceiveRequest& request)
{
    if (stopping_) return false;
    auto answer = std::make_shared<std::promise<bool>>();
    auto ready = answer->get_future();
    const auto token = serviceToken_;
    QMetaObject::invokeMethod(this, [this, token, request, answer] {
        if (*token && !stopping_) showIncoming(request, answer);
        else answer->set_value(false);
    }, Qt::QueuedConnection);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!stopping_ && std::chrono::steady_clock::now() < deadline) {
        if (ready.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready)
            return ready.get();
    }
    return false;
}

void MainWindow::showIncoming(const ReceiveRequest& request,
                              const std::shared_ptr<std::promise<bool>>& answer)
{
    const auto sender = QString::fromStdString(request.peer.name);
    auto box = std::make_unique<QMessageBox>(QMessageBox::Question, tr("接收请求"),
        request.clipboard ? tr("接收来自 %1 的剪贴板文本？").arg(sender) :
        tr("接收来自 %1 的 %2 个文件（%3）？")
            .arg(sender).arg(request.offer.files.size())
            .arg(QLocale().formattedDataSize(static_cast<qint64>(request.offer.total_bytes))),
        QMessageBox::Yes | QMessageBox::No, this);
    box->setTextFormat(Qt::PlainText);
    box->setObjectName("incomingRequest");
    box->setDefaultButton(QMessageBox::No);
    box->setAttribute(Qt::WA_DeleteOnClose);
    if (!request.clipboard) {
        QStringList names;
        for (const auto& entry : request.offer.files) names << QString::fromStdString(entry.rel_path);
        box->setDetailedText(names.join('\n'));
    }
    connect(box.get(), &QMessageBox::finished, this, [answer](int result) {
        answer->set_value(result == QMessageBox::Yes);
    });
    QTimer::singleShot(60000, box.get(), &QMessageBox::reject);
    box.release()->open();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    if (filesAction_->isEnabled() && event->mimeData()->hasUrls()) {
        const auto urls = event->mimeData()->urls();
        if (std::all_of(urls.begin(), urls.end(), [](const auto& url) { return url.isLocalFile(); }))
            event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event)
{
    if (!filesAction_->isEnabled()) return;
    QStringList paths;
    for (const auto& url : event->mimeData()->urls()) {
        if (!url.isLocalFile()) return;
        paths.append(url.toLocalFile());
    }
    if (paths.isEmpty()) return;
    sendFiles(paths);
    event->acceptProposedAction();
}
