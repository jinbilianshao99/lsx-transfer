#include "gui/MainWindow.h"
#include "gui/DeviceListWidget.h"
#include "gui/DiagnosticDialog.h"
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
#include <QStringDecoder>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

using namespace lsx::transfer;
namespace fs = std::filesystem;

namespace {
// Discovery is not authenticated. Compare the exact ID bytes, rendered identically
// on both computers; control bytes and non-ASCII IDs must not disguise a mismatch.
QString displayId(const DeviceInfo& peer)
{
    return QString::fromLatin1(QByteArray::fromStdString(peer.device_id).toPercentEncoding());
}
}

MainWindow::MainWindow(QWidget* parent, DesktopServices desktop)
    : QMainWindow(parent), desktop_(std::move(desktop)),
      configPath_(desktop_.configPath.empty() ? Settings::configPath() : desktop_.configPath),
      settings_(Settings::load(configPath_)), history_(History::lazy(settings_.history_path))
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
    verifyPeer_ = new QPushButton(tr("核对身份"), devicePane);
    verifyPeer_->setObjectName("secondaryButton");
    connect(verifyPeer_, &QPushButton::clicked, this, &MainWindow::verifyPeerIdentity);
    devicesLayout->addWidget(verifyPeer_);
    removeDirect_ = new QPushButton(tr("移除直连"), devicePane);
    removeDirect_->setObjectName("quietButton");
    connect(removeDirect_, &QPushButton::clicked, this, [this] {
        devices_->removeDirect();
        updateActions();
    });
    devicesLayout->addWidget(removeDirect_);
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
    checkAction_ = addActionButton(tr("测试连接"), "secondaryButton");
    checkAction_->setObjectName("checkConnection");
    connect(checkAction_, &QAction::triggered, this, &MainWindow::testConnection);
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
    auto* failureRow = new QHBoxLayout;
    failureSummary_ = new QLabel(queue);
    failureSummary_->setObjectName("failureSummary");
    failureSummary_->setTextFormat(Qt::PlainText);
    failureSummary_->setWordWrap(true);
    failureSummary_->hide();
    failureRow->addWidget(failureSummary_, 1);
    failureDetails_ = new QPushButton(tr("查看诊断"), queue);
    failureDetails_->setObjectName("secondaryButton");
    failureDetails_->hide();
    failureRow->addWidget(failureDetails_);
    queueLayout->addLayout(failureRow);
    connect(failureDetails_, &QPushButton::clicked, this, [this] { showTransferDiagnosis(lastFailure_); });
    connect(transfers_, &QTableWidget::cellActivated, this, [this](int row, int) {
        if (const auto* item = transfers_->item(row, 3))
            showTransferDiagnosis(item->data(Qt::UserRole).toString());
    });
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

MainWindow::~MainWindow()
{
    if (cancelCheck_) *cancelCheck_ = true;
    stopServices();
    // The future owns only a copy of the endpoint and its shared cancellation flag.
}

void MainWindow::startServices(bool persist)
{
    // A staged listener must never approve an offer or advertise before save succeeds.
    stopping_ = true;
    serviceToken_ = std::make_shared<std::atomic<bool>>(false);
    const auto token = serviceToken_;
    const auto committed = std::make_shared<std::atomic<bool>>(false);
    historyDirty_ = true;
    if (!settings_.transfer.key.empty()) {
        TransferCallbacks callbacks;
        callbacks.authFailure = [this, token](const Diagnostic& failure) {
            // This is a rate-limited local warning, not a verified sender or a transfer.
            QMetaObject::invokeMethod(this, [this, token, failure] {
                if (!*token) return;
                showFailure(tr("接收端 · 未验证的连接\n") + diagnosticText(failure), failure);
                statusBar()->showMessage(tr("%1（到传输队列查看诊断）")
                                         .arg(QString::fromStdString(failure.message)), 10000);
            }, Qt::QueuedConnection);
        };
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
                if (record.status != "ok") {
                    const auto result = diagnoseTransfer(record);
                    showFailure(transferReport(record, result), result);
                }
                historyDirty_ = true;
                alert(transferNotification(record, dbError));
            }, Qt::QueuedConnection);
        };
        callbacks.clipboard = [this, token](const DeviceInfo&, const std::string& text) {
            // One complete message, not a byte stream. Do not silently drop an
            // initial U+FEFF or acknowledge replacement characters for malformed text.
            QStringDecoder decoder(QStringDecoder::Utf8,
                QStringDecoder::Flag::Stateless | QStringDecoder::Flag::ConvertInitialBom);
            const QString decoded = decoder(QByteArrayView(text.data(), static_cast<qsizetype>(text.size())));
            if (decoder.hasError()) throw std::runtime_error("剪贴板文本不是有效的 UTF-8");
            auto applied = std::make_shared<std::promise<bool>>();
            auto ready = applied->get_future();
            QMetaObject::invokeMethod(this, [this, token, decoded, applied] {
                try {
                    applied->set_value(*token && desktop_.writeClipboard(*this, decoded));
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
        if (manager_) manager_->retryWeakListener();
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
    // A service restart invalidates announcements, not addresses entered by hand.
    devices_->clearAnnouncements();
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
            if (name->text() != QString::fromStdString(settings_.device.name))
                next.device.name = name->text().trimmed().toStdString();
            next.device.tcp_port = static_cast<std::uint16_t>(port->value());
            // Whitespace can be part of a directory name. Never silently redirect a receipt.
            const auto path = destination->text();
            if (path != QString::fromStdString(settings_.destination.u8string())) {
                if (path.trimmed().isEmpty()) throw std::runtime_error("接收目录不能为空");
                next.destination = fs::u8path(path.toStdString());
            }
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
            const auto previousHistory = history_;
            // The connection is the whole database for :memory:. File-backed
            // sources can still be reopened, e.g. if the file was replaced.
            const bool sameMemory = next.history_path == ":memory:" && previous.history_path == ":memory:";
            const auto nextHistory = sameMemory ? history_ : History::lazy(next.history_path);
            requireIdle();
            stopServices();
            settings_ = std::move(next);
            history_ = nextHistory;
            try {
                startServices(true);
            } catch (const std::exception& saveError) {
                const auto message = std::string(saveError.what());
                stopServices();
                settings_ = previous;
                history_ = previousHistory;
                try {
                    startServices();
                } catch (const std::exception& rollbackError) {
                    updateActions();
                    throw std::runtime_error(message + "；旧服务也未能恢复：" + rollbackError.what());
                }
                throw std::runtime_error(message + "；已恢复原服务配置");
            }
            if (history_ != previousHistory) historyView_->updateHistory({});
            if (settings_.transfer.key != previous.transfer.key) {
                devices_->clearDevices(); // Never retain a chosen recipient across pairing changes.
                updateActions();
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
    if (current && current->device_id == target.device_id && current->name == target.name &&
        current->ip == target.ip &&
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

void MainWindow::testConnection()
{
    const auto peer = devices_->selectedDevice();
    if (!peer || checkResult_.valid()) return;
    const QString endpoint = Discovery::isPeerAddress(peer->ip)
        ? tr("测试目标：TCP %1:%2").arg(QString::fromStdString(peer->ip)).arg(peer->tcp_port)
        : tr("测试目标：无效地址");
    auto* box = new DiagnosticDialog(this, tr("连接诊断"), desktop_.writeClipboard);
    box->showText(endpoint + tr("\n正在连接并检查握手响应，不会发送文件或剪贴板。"), false);
    // Discovery may update the selection during the check. Always label the original snapshot;
    // never attach a result to the current row or automatically contact another endpoint.
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    try {
        checkResult_ = std::async(std::launch::async, [target = *peer, cancel] {
            return checkConnection(target, cancel.get());
        });
    } catch (const std::exception&) {
        delete box;
        alert(tr("无法启动连接测试，请稍后重试。"));
        return;
    }
    cancelCheck_ = cancel;
    updateActions();
    connect(box, &QDialog::finished, this, [cancel] { *cancel = true; });
    auto* poll = new QTimer(this);
    connect(poll, &QTimer::timeout, this,
            [this, cancel, endpoint, poll, view = QPointer<DiagnosticDialog>(box)] {
        if (checkResult_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
        poll->stop();
        poll->deleteLater();
        QString report;
        try {
            report = diagnosticText(checkResult_.get());
        } catch (const std::exception&) {
            report = tr("测试未完成。请确认本机网络可用后重试。");
        }
        cancelCheck_.reset();
        if (view && !*cancel) view->showText(endpoint + "\n" + report);
        updateActions();
    });
    poll->start(50);
    box->open();
}

void MainWindow::showFailure(const QString& report, const Diagnostic& result)
{
    lastFailure_ = report;
    failureSummary_->setText(tr("最近一次异常：%1").arg(QString::fromStdString(result.message)));
    failureSummary_->show();
    failureDetails_->show();
}

void MainWindow::showTransferDiagnosis(const QString& report)
{
    if (report.isEmpty()) return;
    auto* box = new DiagnosticDialog(this, tr("传输诊断"), desktop_.writeClipboard);
    box->showText(report);
    box->open();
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
    if (!clipboard->isValidUtf16()) {
        alert(tr("剪贴板文本包含不完整的 Unicode 字符，未发送。"));
        return;
    }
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
    const auto blocked = devices_->pendingIdentity();
    verifyPeer_->setVisible(blocked.has_value());
    removeDirect_->setVisible(devices_->currentIsDirect());
    const bool busy = outgoing_.size() >= settings_.transfer.max_parallel;
    const bool canSend = !stopping_ && manager_ && selected && !busy;
    const bool weak = settings_.transfer.transport == FileTransport::Hruft;
    // Two different causes: the build lacks HRUFT, or the selected peer sits on the discovery port.
    const bool peerPortBlocked = weak && selected && selected->tcp_port == Discovery::kDiscoveryPort;
    const bool modeAvailable = !weak || (hruftAvailable() && !peerPortBlocked);
    // The v1 challenge can be checked even before a key or local listener is configured.
    checkAction_->setEnabled(selected.has_value() && !checkResult_.valid());
    filesAction_->setEnabled(canSend && modeAvailable);
    clipboardAction_->setEnabled(canSend);
    devices_->setVisible(devices_->count() > 0);
    emptyDevices_->setVisible(devices_->count() == 0);
    deviceCount_->setText(QString::number(devices_->count()));
    hostCaption_->setText(tr("本机 · %1").arg(QString::fromStdString(settings_.device.name)));
    if (blocked) {
        peerTitle_->setText(tr("同一地址出现不同设备 ID"));
        peerAddress_->setText(tr("%1:%2 · 设备 ID：%3\n请先核对对端的「本机地址」，再点「核对身份」。")
            .arg(QString::fromStdString(blocked->ip), QString::number(blocked->tcp_port), displayId(*blocked)));
    } else if (selected) {
        peerTitle_->setText(QString::fromStdString(selected->name));
        const auto hint = filesAction_->isEnabled() ? tr("可拖入文件发送") :
            settings_.transfer.key.empty() ? tr("请先配置共享密钥") :
            busy ? tr("当前发送队列已满") :
            !modeAvailable ? tr("请切换文件传输模式") : tr("服务未就绪，请刷新");
        peerAddress_->setText(tr("%1:%2 · 接收状态未验证 · %3")
            .arg(QString::fromStdString(selected->ip), QString::number(selected->tcp_port), hint));
    } else {
        peerTitle_->setText(tr("选择接收设备"));
        peerAddress_->setText(tr("从左侧选一台设备，或通过 IP 地址直接添加。"));
    }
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
        QString tip;
        const auto weakError = manager_->weakListenerError();
        if (!weakError.empty()) {
            status += tr(" · UDP 重试中");
            tip = tr("%1\n仍可接收 TCP。请检查同号 UDP 端口是否被占用；点击刷新可提前重试。")
                    .arg(QString::fromStdString(weakError));
        }
        const auto discovery = discovery_.status();
        if (!discovery.running) status += tr(" · 仅 IP 直连");
        else if (!discovery.error.empty()) status += tr(" · 发现受限");
        if (!discovery.error.empty()) {
            if (!tip.isEmpty()) tip += '\n';
            tip += QString::fromStdString(discovery.error);
        }
        connectionStatus_->setToolTip(tip);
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
        if (!devices_->addDirect({"", tr("IP 直连").toStdString(), address,
                                  static_cast<std::uint16_t>(port->value()), 0})) {
            dialog.reject();
            alert(tr("该地址有不同的设备 ID。请在列表中选中对应记录，点击「核对身份」。"));
            updateActions();
            return;
        }
        if (discovery_.running()) discovery_.probe(address);
        updateActions();
        dialog.accept();
    });
    dialog.setMinimumWidth(330);
    dialog.exec();
}

void MainWindow::verifyPeerIdentity()
{
    const auto expected = devices_->pendingIdentity();
    if (!expected) return;
    QMessageBox box(QMessageBox::Question, tr("核对身份"),
        tr("请在对端「本机地址」核对下列地址、端口和设备 ID，三者一致才能继续。"),
        QMessageBox::Cancel, this);
    box.setObjectName("verifyIdentity");
    box.setTextFormat(Qt::PlainText);
    box.setInformativeText(tr("%1:%2\n设备 ID：%3\n确认后将替换该地址的旧直连记录。实际发送时仍会校验共享密钥和设备身份。")
        .arg(QString::fromStdString(expected->ip), QString::number(expected->tcp_port), displayId(*expected)));
    auto* agree = box.addButton(tr("核对一致，固定直连"), QMessageBox::AcceptRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() == agree && !devices_->confirmIdentity(*expected))
        alert(tr("设备或地址已变化，未固定。请重新选择并核对身份。"));
    updateActions();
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
    box.setInformativeText(tr("传输端口 %1\n设备 ID：%2\nWindows 防火墙应允许此应用通信。")
                           .arg(QString::number(settings_.device.tcp_port), displayId(settings_.device)));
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
            .arg(sender, QString::number(request.offer.files.size()),
                 QLocale().formattedDataSize(static_cast<qint64>(request.offer.total_bytes))),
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
    // A timeout or shutdown can reject the dialog again before DeferredDelete.
    connect(box.get(), &QMessageBox::finished, this, [answer, deadline](int result) {
        answer->set_value(result == QMessageBox::Yes && std::chrono::steady_clock::now() < deadline);
    }, Qt::SingleShotConnection);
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
