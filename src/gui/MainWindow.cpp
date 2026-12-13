#include "gui/MainWindow.h"
#include "gui/DeviceListWidget.h"
#include "gui/FileSendPreview.h"
#include "gui/HistoryView.h"
#include "gui/TransferPanel.h"
#include "gui/TransferStatus.h"
#include "gui/WorkspaceStyle.h"
#include "gui/SystemClipboard.h"
#include "core/Crypto.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStatusBar>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

using namespace lsx::transfer;
namespace fs = std::filesystem;

MainWindow::MainWindow(QWidget* parent, DesktopServices desktop)
    : QMainWindow(parent), desktop_(std::move(desktop)),
      configPath_(desktop_.configPath.empty() ? Settings::configPath() : desktop_.configPath),
      settings_(Settings::load(configPath_))
{
    setWindowTitle(tr("lsx-transfer · 局域网互传"));
    setWindowIcon(style()->standardIcon(QStyle::SP_DriveNetIcon));
    setStyleSheet(QString::fromLatin1(workspaceStyle));
    resize(1080, 680);
    setMinimumSize(745, 480);
    setAcceptDrops(true);

    auto* workspace = new QWidget(this);
    workspace->setObjectName("workspace");
    auto* page = new QVBoxLayout(workspace);
    page->setContentsMargins(24, 21, 24, 18);
    page->setSpacing(17);
    auto* header = new QHBoxLayout;
    header->setSpacing(12);
    auto* mark = new QLabel(QStringLiteral("↔"), workspace);
    mark->setObjectName("brandMark");
    mark->setFixedSize(47, 47);
    mark->setAlignment(Qt::AlignCenter);
    header->addWidget(mark);
    auto* identity = new QVBoxLayout;
    identity->setSpacing(2);
    auto* title = new QLabel(tr("局域网互传"), workspace);
    title->setObjectName("brand");
    hostCaption_ = new QLabel(workspace);
    hostCaption_->setObjectName("hostCaption");
    hostCaption_->setTextFormat(Qt::PlainText);
    identity->addWidget(title);
    identity->addWidget(hostCaption_);
    header->addLayout(identity, 1);
    auto* localButton = new QPushButton(tr("本机地址"), workspace);
    localButton->setObjectName("quietButton");
    connect(localButton, &QPushButton::clicked, this, &MainWindow::showLocalAddresses);
    header->addWidget(localButton);
    auto* settingsButton = new QPushButton(tr("设置"), workspace);
    settingsButton->setObjectName("secondaryButton");
    connect(settingsButton, &QPushButton::clicked, this, &MainWindow::editSettings);
    header->addWidget(settingsButton);
    page->addLayout(header);

    auto* columns = new QHBoxLayout;
    columns->setSpacing(16);
    auto* devicePane = new QFrame(workspace);
    devicePane->setObjectName("devicePane");
    devicePane->setMinimumWidth(220);
    devicePane->setMaximumWidth(300);
    auto* devicesLayout = new QVBoxLayout(devicePane);
    devicesLayout->setContentsMargins(15, 15, 15, 15);
    devicesLayout->setSpacing(12);
    auto* deviceHeader = new QHBoxLayout;
    auto* deviceHeading = new QLabel(tr("设备"), devicePane);
    deviceHeading->setObjectName("sectionTitle");
    deviceHeader->addWidget(deviceHeading);
    deviceCount_ = new QLabel(devicePane);
    deviceCount_->setObjectName("deviceCount");
    deviceHeader->addWidget(deviceCount_);
    deviceHeader->addStretch();
    auto* refresh = new QPushButton(tr("刷新"), devicePane);
    refresh->setObjectName("quietButton");
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshServices);
    deviceHeader->addWidget(refresh);
    devicesLayout->addLayout(deviceHeader);

    devices_ = new DeviceListWidget(devicePane);
    devicesLayout->addWidget(devices_, 1);
    emptyDevices_ = new QLabel(tr("等待附近设备上线。也可以通过 IP 地址直接添加。"), devicePane);
    emptyDevices_->setObjectName("emptyDevices");
    emptyDevices_->setWordWrap(true);
    emptyDevices_->setAlignment(Qt::AlignCenter);
    emptyDevices_->setMargin(15);
    devicesLayout->addWidget(emptyDevices_, 1);
    auto* addPeer = new QPushButton(tr("＋ IP 直连"), devicePane);
    addPeer->setObjectName("secondaryButton");
    connect(addPeer, &QPushButton::clicked, this, &MainWindow::addDirectPeer);
    devicesLayout->addWidget(addPeer);
    columns->addWidget(devicePane, 1);

    auto* mainColumn = new QVBoxLayout;
    mainColumn->setSpacing(14);
    peerCard_ = new QFrame(workspace);
    peerCard_->setObjectName("peerCard");
    auto* peerLayout = new QVBoxLayout(peerCard_);
    peerLayout->setContentsMargins(20, 18, 20, 18);
    peerLayout->setSpacing(10);
    auto* peerHeader = new QHBoxLayout;
    peerTitle_ = new QLabel(peerCard_);
    peerTitle_->setObjectName("peerTitle");
    peerTitle_->setTextFormat(Qt::PlainText);
    peerTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    peerHeader->addWidget(peerTitle_, 1);
    modeLabel_ = new QLabel(peerCard_);
    modeLabel_->setObjectName("modeLabel");
    peerHeader->addWidget(modeLabel_);
    peerLayout->addLayout(peerHeader);
    peerAddress_ = new QLabel(peerCard_);
    peerAddress_->setObjectName("peerAddress");
    peerAddress_->setTextFormat(Qt::PlainText);
    peerAddress_->setWordWrap(true);
    peerLayout->addWidget(peerAddress_);
    auto* actions = new QHBoxLayout;
    actions->setSpacing(9);
    const auto addActionButton = [&](const QString& label, const char* styleName) {
        auto* action = new QAction(label, this);
        auto* button = new QPushButton(label, peerCard_);
        button->setObjectName(styleName);
        connect(button, &QPushButton::clicked, action, &QAction::trigger);
        connect(action, &QAction::changed, button, [button, action] {
            button->setEnabled(action->isEnabled());
        });
        actions->addWidget(button);
        return action;
    };
    filesAction_ = addActionButton(tr("发送文件"), "primaryButton");
    clipboardAction_ = addActionButton(tr("发送剪贴板"), "secondaryButton");
    connect(filesAction_, &QAction::triggered, this, &MainWindow::chooseFiles);
    connect(clipboardAction_, &QAction::triggered, this, &MainWindow::sendClipboard);
    actions->addStretch();
    peerLayout->addLayout(actions);
    mainColumn->addWidget(peerCard_);

    auto* activityCard = new QFrame(workspace);
    activityCard->setObjectName("activityCard");
    auto* activity = new QVBoxLayout(activityCard);
    activity->setContentsMargins(13, 8, 13, 13);
    auto* tabs = new QTabWidget(activityCard);
    tabs->setObjectName("activityTabs");
    activity->addWidget(tabs);
    auto* queue = new QWidget(tabs);
    auto* queueLayout = new QVBoxLayout(queue);
    queueLayout->setContentsMargins(0, 8, 0, 0);
    transfers_ = new TransferPanel(queue);
    queueLayout->addWidget(transfers_, 1);
    emptyQueue_ = new QLabel(tr("传输会在这里显示进度"), queue);
    emptyQueue_->setObjectName("emptyQueue");
    emptyQueue_->setAlignment(Qt::AlignCenter);
    queueLayout->addWidget(emptyQueue_, 1);
    historyView_ = new HistoryView(tabs);
    tabs->addTab(queue, tr("传输队列"));
    tabs->addTab(historyView_, tr("历史记录"));
    connect(transfers_->model(), &QAbstractItemModel::rowsInserted, this, [this] {
        transfers_->show();
        emptyQueue_->hide();
    });
    transfers_->hide();
    mainColumn->addWidget(activityCard, 1);
    columns->addLayout(mainColumn, 3);
    page->addLayout(columns, 1);
    setCentralWidget(workspace);

    connectionStatus_ = new QLabel(this);
    connectionStatus_->setObjectName("connectionStatus");
    statusBar()->addPermanentWidget(connectionStatus_);
    connect(devices_, &QListWidget::itemSelectionChanged, this, &MainWindow::updateActions);
    connect(devices_, &QListWidget::itemDoubleClicked, this, [this] { chooseFiles(); });
    connect(tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (index == 1) historyDirty_ = true;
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

    auto* activityTimer = new QTimer(this);
    connect(activityTimer, &QTimer::timeout, this, &MainWindow::refreshActivity);
    activityTimer->start(100);

    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        devices_->removeExpired();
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

void MainWindow::startServices(bool persist)
{
    // A staged listener must never approve an offer or advertise before save succeeds.
    stopping_ = true;
    serviceToken_ = std::make_shared<std::atomic<bool>>(false);
    const auto token = serviceToken_;
    const auto committed = std::make_shared<std::atomic<bool>>(false);
    history_ = History::lazy(settings_.history_path);
    historyDirty_ = true;
    if (!settings_.transfer.key.empty()) {
        TransferCallbacks callbacks;
        callbacks.accept = [this, token, automatic = settings_.auto_accept](const ReceiveRequest& request) {
            {
                std::lock_guard<std::mutex> guard(acceptGate_);
                if (!*token || stopping_) return false;
            }
            return automatic || acceptRequest(request);
        };
        callbacks.progress = [this, token](const TransferRecord& record, std::uint64_t bytes) {
            if (!*token) return;
            std::lock_guard<std::mutex> guard(progressMutex_);
            // One pending sample per transfer; GUI drains at most ten times per second.
            auto it = pendingProgress_.find(record.id);
            if (it == pendingProgress_.end()) pendingProgress_.emplace(record.id, Progress{record, bytes});
            else it->second.bytes = bytes;
        };
        callbacks.finished = [this, token, committed, history = history_](const TransferRecord& record) {
            if (!*committed) return;
            std::optional<std::uint64_t> last;
            {
                std::lock_guard<std::mutex> guard(progressMutex_);
                auto pending = pendingProgress_.find(record.id);
                if (pending != pendingProgress_.end()) {
                    last = pending->second.bytes;
                    pendingProgress_.erase(pending);
                }
            }
            QString dbError;
            try {
                history->add(record);
            } catch (const std::exception& error) {
                dbError = QString::fromUtf8(error.what());
            }
            QMetaObject::invokeMethod(this, [this, token, record, dbError, last] {
                if (!*token) return;
                if (last) transfers_->updateTransfer(record, *last);
                transfers_->complete(record);
                historyDirty_ = true;
                alert(transferNotification(record, dbError));
            }, Qt::QueuedConnection);
        };
        callbacks.clipboard = [this, token](const DeviceInfo&, const std::string& text) {
            auto applied = std::make_shared<std::promise<bool>>();
            auto ready = applied->get_future();
            QMetaObject::invokeMethod(this, [this, token, text, applied] {
                try {
                    applied->set_value(*token && desktop_.writeClipboard(*this, QString::fromStdString(text)));
                } catch (...) {
                    applied->set_exception(std::current_exception());
                }
            }, Qt::QueuedConnection);
            while (*token) {
                if (ready.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready) {
                    if (ready.get()) return;
                    break;
                }
            }
            throw std::runtime_error("无法写入系统剪贴板，请检查是否被其他应用占用");
        };
        auto options = settings_.transfer;
        if (desktop_.loopbackOnly) options.loopback_only = true;
        auto manager = std::make_unique<TransferManager>(settings_.device, options, callbacks);
        manager->listen(settings_.destination, true);
        manager_ = std::move(manager);
    }
    if (persist) settings_.save(configPath_);
    *committed = true;
    stopping_ = false;
    *token = true;
    startDiscovery();
    updateActions();
}

void MainWindow::startDiscovery()
{
    if (!desktop_.discover || desktop_.loopbackOnly || !manager_ || !manager_->listening()) return;
    try {
        discovery_.start(settings_.device, [this, token = serviceToken_](const DeviceInfo& device) {
            QMetaObject::invokeMethod(this, [this, token, device] {
                if (!*token) return;
                devices_->found(device);
                updateActions();
            }, Qt::QueuedConnection);
        });
    } catch (const std::exception& error) {
        alert(tr("发现不可用，仍可 IP 直连 · %1").arg(QString::fromUtf8(error.what())));
    }
}

void MainWindow::refreshServices()
{
    try {
        if (settings_.transfer.key.empty()) {
            alert(tr("请先在设置中配置共享密钥，配置后才会公告本机。"));
        } else if (!manager_ || !manager_->listening()) {
            requireIdle();
            stopServices();
            startServices();
        } else if (!discovery_.running()) {
            startDiscovery();
        } else {
            discovery_.announceNow();
            statusBar()->showMessage(tr("正在刷新局域网设备…"), 2600);
        }
    } catch (const std::exception& error) {
        alert(QString::fromUtf8(error.what()));
    }
    updateActions();
}

void MainWindow::requireIdle()
{
    // Close admission while checking active workers. A newly accepted socket
    // cannot authorize a transfer between this check and stopServices().
    std::lock_guard<std::mutex> guard(acceptGate_);
    if (!outgoing_.empty() || (manager_ && manager_->receiving()))
        throw std::runtime_error("请等待当前传输结束后再修改设置或重启服务");
    stopping_ = true;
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
    pendingProgress_.clear(); // All producers have joined.
    transfers_->discardIncomplete();
    emptyQueue_->setVisible(transfers_->rowCount() == 0);
    transfers_->setVisible(transfers_->rowCount() > 0);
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
    destination->setObjectName("receiveDestination");
    name->setObjectName("deviceName");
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
    connect(copy, &QPushButton::clicked, &dialog, [this, key, &dialog] {
        if (!desktop_.writeClipboard(dialog, key->text())) alert(tr("无法复制共享密钥"));
    });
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
    auto* mode = new QComboBox(&dialog);
    mode->addItems({tr("TCP · 通用"), tr("HRUFT · 弱网（UDT4）")});
    mode->setObjectName("fileTransport");
    const bool requestedWeak = settings_.transfer.transport == FileTransport::Hruft;
    mode->setCurrentIndex(requestedWeak && hruftAvailable() ? 1 : 0);
    if (!hruftAvailable()) {
        if (auto* items = qobject_cast<QStandardItemModel*>(mode->model()))
            items->item(1)->setEnabled(false);
    }
    form->addRow(tr("文件传输模式"), mode);
    auto* modeHint = new QLabel(hruftAvailable()
        ? tr("HRUFT 需要对端支持对应 UDP 端口。剪贴板使用 TCP。")
        : requestedWeak ? tr("原配置为 HRUFT，当前构建不支持。保存将改为 TCP，取消则保留原配置。")
                        : tr("当前构建未包含 HRUFT 弱网模式。"), &dialog);
    modeHint->setObjectName("hostCaption");
    form->addRow(modeHint);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        try {
            Settings next = settings_;
            next.device.name = name->text().trimmed().toStdString();
            next.device.tcp_port = static_cast<std::uint16_t>(port->value());
            next.destination = fs::u8path(destination->text().trimmed().toStdString());
            const auto value = key->text().trimmed().toStdString();
            next.transfer.key = value.empty() ? Bytes{} : keyFromBase64(value);
            next.auto_accept = automatic->isChecked();
            next.transfer.encrypt = encrypt->isChecked();
            next.transfer.gzip = compression->currentIndex() == 1;
            next.transfer.transport = mode->currentIndex() == 1 ? FileTransport::Hruft : FileTransport::Tcp;
            next = next.prepare(configPath_);
            if (next.device.tcp_port == Discovery::kDiscoveryPort &&
                settings_.device.tcp_port != Discovery::kDiscoveryPort)
                throw std::runtime_error("45678 已用于 UDP 设备发现，请选择其他传输端口");
            const auto previous = settings_;
            requireIdle();
            stopServices();
            settings_ = std::move(next);
            try {
                startServices(true);
            } catch (const std::exception& saveError) {
                const auto message = std::string(saveError.what());
                stopServices();
                settings_ = previous;
                try {
                    startServices();
                } catch (const std::exception& rollbackError) {
                    updateActions();
                    throw std::runtime_error(message + "；旧服务也未能恢复：" + rollbackError.what());
                }
                throw std::runtime_error(message + "；已恢复原服务配置");
            }
            dialog.accept();
        } catch (const std::exception& error) {
            QMessageBox::warning(&dialog, tr("无法保存设置"), QString::fromUtf8(error.what()));
        }
    });
    dialog.resize(720, dialog.sizeHint().height());
    dialog.exec();
}

bool MainWindow::sameTarget(const DeviceInfo& target, const std::shared_ptr<std::atomic<bool>>& token)
{
    const auto current = devices_->selectedDevice();
    if (current && current->device_id == target.device_id && current->ip == target.ip &&
        current->tcp_port == target.tcp_port && token && token == serviceToken_ && *token) return true;
    alert(tr("接收设备或地址已变化，未发送。请重新选择接收设备。"));
    return false;
}

void MainWindow::chooseFiles()
{
    const auto target = devices_->selectedDevice();
    if (!target || !filesAction_->isEnabled()) return;
    const auto token = serviceToken_;
    const auto paths = desktop_.chooseFiles ? desktop_.chooseFiles(this) :
        QFileDialog::getOpenFileNames(this, tr("选择要发送的文件"));
    if (!paths.isEmpty() && sameTarget(*target, token)) sendFiles(paths, *target);
}

bool MainWindow::sendFiles(const QStringList& paths, const DeviceInfo& target)
{
    const auto token = serviceToken_;
    if (paths.isEmpty() || !filesAction_->isEnabled()) return false;
    if (static_cast<std::size_t>(paths.size()) > maxFiles) {
        alert(tr("每批最多发送 %1 个文件，请分批选择。").arg(maxFiles));
        return false;
    }
    try {
        FileSendPreview::Paths selected;
        selected.reserve(static_cast<std::size_t>(paths.size()));
        for (const auto& path : paths) selected.push_back(fs::u8path(path.toStdString()));
        const auto files = std::make_shared<const FileSendPreview::Paths>(std::move(selected));
        FileSendPreview preview(target, files, this);
        if (preview.exec() != QDialog::Accepted) {
            statusBar()->showMessage(tr("已取消，未发送文件"), 3000);
            return false;
        }
        // Device discovery and queue updates continue while the dialog is open.
        if (!sameTarget(target, token) || !filesAction_->isEnabled()) return false;
        return enqueue([this, target, files](const TransferManager& manager) {
            manager.sendFiles(target, *files, &stopping_);
        });
    } catch (const std::exception& error) {
        alert(QString::fromUtf8(error.what()));
        return false;
    }
}

void MainWindow::sendClipboard()
{
    const auto device = devices_->selectedDevice();
    if (!device) return;
    const auto token = serviceToken_;
    const auto clipboard = desktop_.readClipboard(*this);
    if (!clipboard) {
        alert(tr("剪贴板没有可发送的文本，或正在被其他应用占用"));
        return;
    }
    // Native clipboard reads can process GUI events before returning.
    if (!sameTarget(*device, token) || !clipboardAction_->isEnabled()) return;
    const auto text = clipboard->toStdString();
    if (!enqueue([this, device = *device, text](const TransferManager& manager) {
            manager.sendClipboard(device, text, &stopping_);
        }))
        alert(tr("已有传输在进行，或接收服务未就绪，剪贴板未发送。"));
}

bool MainWindow::enqueue(std::function<void(const TransferManager&)> work)
{
    if (stopping_ || !manager_ || outgoing_.size() >= settings_.transfer.max_parallel) return false;
    try {
        auto done = std::make_shared<std::atomic<bool>>(false);
        outgoing_.reserve(settings_.transfer.max_parallel);
        outgoing_.push_back({done, std::thread([this, done, token = serviceToken_, work = std::move(work)] {
            try {
                work(*manager_);
            } catch (const std::exception& error) {
                const auto message = QString::fromUtf8(error.what());
                QMetaObject::invokeMethod(this, [this, message] { alert(message); }, Qt::QueuedConnection);
            }
            *done = true;
            QMetaObject::invokeMethod(this, [this, token] {
                if (*token) reapOutgoing();
            }, Qt::QueuedConnection);
        })});
    } catch (const std::exception& error) {
        alert(QString::fromUtf8(error.what()));
        return false;
    }
    statusBar()->showMessage(tr("正在准备传输…"), 3000);
    updateActions();
    return true;
}

void MainWindow::reapOutgoing()
{
    // Free capacity on completion instead of waiting for the next peer-expiry tick.
    for (auto it = outgoing_.begin(); it != outgoing_.end();) {
        if (!*it->done) {
            ++it;
            continue;
        }
        it->thread.join();
        it = outgoing_.erase(it);
    }
    updateActions();
}

void MainWindow::updateActions()
{
    const auto selected = devices_->selectedDevice();
    const bool canSend = !stopping_ && manager_ && selected &&
                         outgoing_.size() < settings_.transfer.max_parallel;
    const bool weak = settings_.transfer.transport == FileTransport::Hruft;
    // Two different causes: the build lacks HRUFT, or the selected peer sits on the discovery port.
    const bool peerPortBlocked = weak && selected && selected->tcp_port == Discovery::kDiscoveryPort;
    const bool modeAvailable = !weak || (hruftAvailable() && !peerPortBlocked);
    filesAction_->setEnabled(canSend && modeAvailable);
    clipboardAction_->setEnabled(canSend);
    devices_->setVisible(devices_->count() > 0);
    emptyDevices_->setVisible(devices_->count() == 0);
    deviceCount_->setText(QString::number(devices_->count()));
    hostCaption_->setText(tr("本机 · %1").arg(QString::fromStdString(settings_.device.name)));
    peerTitle_->setText(selected ? QString::fromStdString(selected->name) : tr("选择接收设备"));
    peerAddress_->setText(selected ?
        tr("%1:%2 · 接收状态未验证").arg(QString::fromStdString(selected->ip)).arg(selected->tcp_port)
            + (modeAvailable ? tr(" · 可拖入文件发送") : QString()) :
        tr("从左侧选一台设备，或通过 IP 地址直接添加。"));
    modeLabel_->setText(peerPortBlocked ? tr("对端使用 45678，HRUFT 无法连接；请改用 TCP") :
                        !modeAvailable ? tr("HRUFT 不可用，请在设置中改用 TCP") :
                        weak ? tr("HRUFT 弱网") : tr("TCP 通用"));
    QString status;
    if (settings_.transfer.key.empty()) {
        status = tr("请在设置中配置共享密钥");
    } else if (manager_ && manager_->listening()) {
        status = manager_->weakListening() ? tr("监听 TCP / UDP %1").arg(manager_->port()) :
                                            tr("监听 TCP %1").arg(manager_->port());
        if (manager_->port() == Discovery::kDiscoveryPort)
            status += tr(" · 该端口仅可接收 TCP");
        const auto discovery = discovery_.status();
        if (!discovery.running) status += tr(" · 仅 IP 直连");
        else if (!discovery.error.empty()) status += tr(" · 发现受限");
        connectionStatus_->setToolTip(QString::fromStdString(discovery.error));
    } else {
        if (discovery_.running()) discovery_.stop();
        status = tr("接收服务离线 · 点击刷新重试");
        connectionStatus_->setToolTip(manager_ ? QString::fromStdString(manager_->listenerError()) : QString());
    }
    connectionStatus_->setText(status);
}

void MainWindow::addDirectPeer()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("IP 直连"));
    auto* form = new QFormLayout(&dialog);
    auto* ip = new QLineEdit(&dialog);
    ip->setObjectName("directAddress");
    ip->setPlaceholderText("192.168.1.20");
    auto* port = new QSpinBox(&dialog);
    port->setRange(1, 65535);
    port->setValue(45679);
    form->addRow(tr("对端 IPv4"), ip);
    form->addRow(tr("对端传输端口"), port);
    auto* hint = new QLabel(tr("请在对端打开应用的「本机地址」查看。"), &dialog);
    form->addRow(hint);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("添加设备"));
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto address = ip->text().trimmed().toStdString();
        if (!Discovery::isPeerAddress(address)) {
            hint->setText(tr("请输入有效的 IPv4 地址。"));
            ip->setFocus();
            return;
        }
        devices_->addDirect({"", tr("IP 直连").toStdString(), address,
                             static_cast<std::uint16_t>(port->value()), 0});
        if (discovery_.running()) discovery_.probe(address);
        updateActions();
        dialog.accept();
    });
    dialog.setMinimumWidth(330);
    dialog.exec();
}

void MainWindow::showLocalAddresses()
{
    QStringList addresses;
    for (const auto& ip : Discovery::localAddresses())
        addresses.append(QString::fromStdString(ip));
    const auto address = addresses.isEmpty() ? tr("当前没有可用的非环回 IPv4 网卡") : addresses.join('\n');
    QMessageBox box(QMessageBox::Information, tr("本机地址"), address, QMessageBox::Close, this);
    box.setTextFormat(Qt::PlainText);
    box.setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    box.setInformativeText(tr("传输端口 %1。Windows 防火墙应允许此应用通信。")
                           .arg(settings_.device.tcp_port));
    box.exec();
}

void MainWindow::setDragActive(bool active)
{
    peerCard_->setProperty("dragActive", active);
    peerCard_->style()->unpolish(peerCard_);
    peerCard_->style()->polish(peerCard_);
    peerCard_->update();
}

void MainWindow::refreshActivity()
{
    std::map<std::string, Progress> pending;
    {
        std::lock_guard<std::mutex> guard(progressMutex_);
        pending.swap(pendingProgress_);
    }
    for (const auto& entry : pending)
        transfers_->updateTransfer(entry.second.record, entry.second.bytes);

    try {
        if (historyQuery_.valid()) {
            if (historyQuery_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
            auto records = historyQuery_.get();
            if (history_ == querySource_ && historyView_->isVisible())
                historyView_->updateHistory(records);
            querySource_.reset();
        }
        if (!history_ || !historyDirty_ || !historyView_->isVisible()) return;
        historyDirty_ = false;
        querySource_ = history_;
        historyQuery_ = std::async(std::launch::async, [history = history_] { return history->list(); });
    } catch (const std::exception& error) {
        if (querySource_ == history_) alert(tr("历史记录读取失败 · %1").arg(QString::fromUtf8(error.what())));
        querySource_.reset();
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
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + desktop_.confirmationTimeout;
    auto answer = std::make_shared<std::promise<bool>>();
    auto ready = answer->get_future();
    const auto token = serviceToken_;
    QMetaObject::invokeMethod(this, [this, token, request, answer, deadline] {
        if (*token && !stopping_ && Clock::now() < deadline) showIncoming(request, answer, deadline);
        else answer->set_value(false);
    }, Qt::QueuedConnection);
    while (!stopping_ && Clock::now() < deadline) {
        const auto poll = std::min(deadline, Clock::now() + std::chrono::milliseconds(100));
        if (ready.wait_until(poll) == std::future_status::ready)
            return ready.get() && !stopping_ && Clock::now() < deadline;
    }
    return false;
}

void MainWindow::showIncoming(const ReceiveRequest& request,
                              const std::shared_ptr<std::promise<bool>>& answer,
                              std::chrono::steady_clock::time_point deadline)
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
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (remaining.count() <= 0) {
        answer->set_value(false);
        return;
    }
    connect(box.get(), &QMessageBox::finished, this, [answer, deadline](int result) {
        answer->set_value(result == QMessageBox::Yes && std::chrono::steady_clock::now() < deadline);
    });
    QTimer::singleShot(static_cast<int>(remaining.count()), Qt::PreciseTimer, box.get(), &QMessageBox::reject);
    box.release()->open();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    event->ignore();
    if (!filesAction_->isEnabled() || !event->possibleActions().testFlag(Qt::CopyAction) ||
        !event->mimeData()->hasUrls()) return;
    const auto urls = event->mimeData()->urls();
    if (urls.isEmpty() || !std::all_of(urls.begin(), urls.end(), [](const auto& url) {
            return url.isLocalFile();
        })) return;
    setDragActive(true);
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void MainWindow::dragLeaveEvent(QDragLeaveEvent* event)
{
    setDragActive(false);
    QMainWindow::dragLeaveEvent(event);
}

void MainWindow::dropEvent(QDropEvent* event)
{
    setDragActive(false);
    event->ignore();
    if (!filesAction_->isEnabled() || !event->possibleActions().testFlag(Qt::CopyAction)) return;
    const auto target = devices_->selectedDevice();
    if (!target) return;
    QStringList paths;
    for (const auto& url : event->mimeData()->urls()) {
        if (!url.isLocalFile()) return;
        paths.append(url.toLocalFile());
    }
    if (!sendFiles(paths, *target)) return;
    event->setDropAction(Qt::CopyAction);
    event->accept();
}
