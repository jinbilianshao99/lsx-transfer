#include "gui/MainWindow.h"
#include "gui/DeviceListWidget.h"
#include "gui/HistoryView.h"
#include "gui/TransferPanel.h"
#include "gui/WorkspaceStyle.h"
#include "gui/SystemClipboard.h"
#include "core/Crypto.h"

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
#include <QStatusBar>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

using namespace lsx::transfer;
namespace fs = std::filesystem;

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent), configPath_(Settings::configPath()), settings_(Settings::load(configPath_))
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
    connect(refresh, &QPushButton::clicked, this, [this] {
        discovery_.announceNow();
        statusBar()->showMessage(tr("正在刷新局域网设备…"), 2600);
    });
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
            QMetaObject::invokeMethod(this, [this, token, text, applied] {
                applied->set_value(*token && writeSystemClipboard(*this, QString::fromStdString(text)));
            }, Qt::QueuedConnection);
            while (*token) {
                if (ready.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready) {
                    if (ready.get()) return;
                    break;
                }
            }
            throw std::runtime_error("无法写入系统剪贴板，请检查是否被其他应用占用");
        };
        auto manager = std::make_unique<TransferManager>(settings_.device, settings_.transfer, callbacks);
        manager->listen(settings_.destination);
        manager_ = std::move(manager);
    }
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
    connect(copy, &QPushButton::clicked, &dialog, [this, key, &dialog] {
        if (!writeSystemClipboard(dialog, key->text())) alert(tr("无法复制共享密钥"));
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
    mode->setCurrentIndex(settings_.transfer.transport == FileTransport::Hruft ? 1 : 0);
    mode->setEnabled(hruftAvailable());
    form->addRow(tr("文件传输模式"), mode);
    auto* modeHint = new QLabel(hruftAvailable()
        ? tr("HRUFT 需要对端支持对应 UDP 端口。剪贴板使用 TCP。")
        : tr("当前构建未包含 HRUFT 弱网模式。"), &dialog);
    modeHint->setObjectName("hostCaption");
    form->addRow(modeHint);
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
            next.transfer.transport = mode->currentIndex() == 1 ? FileTransport::Hruft : FileTransport::Tcp;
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
    const auto clipboard = readSystemClipboard(*this);
    if (!clipboard) {
        alert(tr("剪贴板没有可发送的文本，或正在被其他应用占用"));
        return;
    }
    const auto text = clipboard->toStdString();
    enqueue([this, device = *device, text](const TransferManager& manager) {
        manager.sendClipboard(device, text, &stopping_);
    });
}

void MainWindow::enqueue(std::function<void(const TransferManager&)> work)
{
    if (!manager_ || outgoing_.size() >= settings_.transfer.max_parallel) return;
    statusBar()->showMessage(tr("正在准备传输…"), 3000);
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
    const auto selected = devices_->selectedDevice();
    const bool canSend = manager_ && selected && outgoing_.size() < settings_.transfer.max_parallel;
    filesAction_->setEnabled(canSend);
    clipboardAction_->setEnabled(canSend);
    devices_->setVisible(devices_->count() > 0);
    emptyDevices_->setVisible(devices_->count() == 0);
    deviceCount_->setText(QString::number(devices_->count()));
    hostCaption_->setText(tr("本机 · %1").arg(QString::fromStdString(settings_.device.name)));
    peerTitle_->setText(selected ? QString::fromStdString(selected->name) : tr("选择接收设备"));
    peerAddress_->setText(selected ?
        tr("%1:%2 · 可拖入文件发送").arg(QString::fromStdString(selected->ip)).arg(selected->tcp_port) :
        tr("从左侧选一台设备，或通过 IP 地址直接添加。"));
    const bool weak = settings_.transfer.transport == FileTransport::Hruft;
    modeLabel_->setText(weak ? tr("HRUFT 弱网") : tr("TCP 通用"));
    if (settings_.transfer.key.empty()) {
        connectionStatus_->setText(tr("请在设置中配置共享密钥"));
    } else if (manager_) {
        connectionStatus_->setText(manager_->weakListening() ?
            tr("监听 TCP / UDP %1").arg(manager_->port()) :
            tr("监听 TCP %1").arg(manager_->port()));
    } else {
        connectionStatus_->setText(tr("接收服务离线"));
    }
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
        discovery_.probe(address);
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
        if (!urls.isEmpty() && std::all_of(urls.begin(), urls.end(), [](const auto& url) {
                return url.isLocalFile();
            })) {
            setDragActive(true);
            event->acceptProposedAction();
        }
    }
}

void MainWindow::dragLeaveEvent(QDragLeaveEvent* event)
{
    setDragActive(false);
    QMainWindow::dragLeaveEvent(event);
}

void MainWindow::dropEvent(QDropEvent* event)
{
    setDragActive(false);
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
