#include "core/Crypto.h"
#include "core/Settings.h"
#include "core/Transfer.h"
#include "gui/MainWindow.h"
#include "gui/DeviceListWidget.h"
#include "gui/TransferPanel.h"
#include "gui/HistoryView.h"
#include "gui/TransferStatus.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDragEnterEvent>
#include <QStatusBar>
#include <QTabWidget>
#include <QFile>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QDialogButtonBox>
#include <QTimer>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <future>
#include <mutex>

using namespace lsx::transfer;
namespace fs = std::filesystem;

class TestWindow : public MainWindow {
public:
    using MainWindow::MainWindow;
    using MainWindow::dragEnterEvent;
    using MainWindow::dropEvent;
};

class GuiTest : public QObject {
    Q_OBJECT
private slots:
    void selectedPeerExpiry();
    void historyRefresh();
    void queueRetentionAndContentTypes();
    void legacyTransport();
    void settingsAndListenerRecovery();
    void previewSelectedFiles();
    void hruftPeerOnDiscoveryPort();
    void dragFileAndAcceptClipboard();
};

void GuiTest::selectedPeerExpiry()
{
    DeviceListWidget devices;
    devices.found({"expired", "原接收端", "127.0.0.1", 45001, nowMs() - 10000});
    devices.found({"live", "在线设备", "127.0.0.1", 45002, nowMs()});
    devices.setCurrentRow(0);
    QVERIFY(devices.selectedDevice().has_value());
    devices.removeExpired();
    QCOMPARE(devices.count(), 1);
    QVERIFY(!devices.selectedDevice().has_value());
    devices.setCurrentRow(0);
    devices.found({"expired2", "临时设备", "127.0.0.1", 45003, nowMs() - 10000});
    devices.removeExpired();
    QVERIFY(devices.selectedDevice() && devices.selectedDevice()->device_id == "live");
}

void GuiTest::historyRefresh()
{
    HistoryView history;
    TransferRecord record;
    record.id = "result";
    record.direction = "send";
    record.status = "failed";
    record.error = "未完成";
    history.updateHistory({record});
    QSignalSpy changes(history.model(), &QAbstractItemModel::dataChanged);
    history.updateHistory({record});
    QCOMPARE(changes.size(), 0);
    record.status = "ok";
    record.error.clear();
    history.updateHistory({record});
    QCOMPARE(history.item(0, 4)->text(), QString("已完成"));
    QVERIFY(history.item(0, 4)->toolTip().isEmpty());
    QVERIFY(changes.size() >= 1);

    const auto success = transferNotification(record, "无法保存");
    QVERIFY(success.contains("传输完成") && success.contains("历史记录写入失败"));
    record.status = "committed_unconfirmed";
    const auto uncertain = transferNotification(record, "无法保存");
    QVERIFY(uncertain.contains("回执未送达") && uncertain.contains("历史记录写入失败"));
    record.status = "failed";
    record.error = "无法读取文件";
    const auto failure = transferNotification(record, "无法保存");
    QVERIFY(failure.contains("无法读取文件") && failure.contains("历史记录写入失败"));
}

void GuiTest::queueRetentionAndContentTypes()
{
    TransferPanel panel;
    TransferRecord file;
    file.id = "early-failure";
    file.status = "failed";
    panel.complete(file);
    QCOMPARE(panel.item(0, 1)->text(), QString("文件"));
    TransferRecord clipboard;
    clipboard.id = "empty";
    clipboard.clipboard = true;
    clipboard.status = "committed_unconfirmed";
    panel.complete(clipboard);
    QCOMPARE(panel.item(0, 1)->text(), QString("剪贴板"));
    QCOMPARE(panel.item(0, 3)->text(), QString("已接收，回执未送达"));
    file.id = "active";
    file.total_bytes = 5000;
    for (unsigned i = 0; i < 5000; ++i) panel.updateTransfer(file, i);
    for (std::size_t i = 0; i < TransferPanel::completedLimit + 10; ++i) {
        clipboard.id = std::to_string(i);
        panel.complete(clipboard);
    }
    QCOMPARE(panel.rowCount(), int(TransferPanel::completedLimit + 1));
    file.status = "unconfirmed";
    panel.complete(file);
    QCOMPARE(panel.rowCount(), int(TransferPanel::completedLimit));
    QCOMPARE(panel.item(panel.rowCount() - 1, 3)->text(), QString("对端结果未确认"));
}

void GuiTest::legacyTransport()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    DesktopServices desktop;
    desktop.configPath = root / "settings.ini";
    desktop.discover = false;
    desktop.loopbackOnly = true;
    Settings settings;
    settings.device = {randomId(), "图形界面测试", "127.0.0.1", 45679, 0};
    settings.destination = root / "inbox";
    settings.history_path = root / "history.db";
    settings.transfer.transport = FileTransport::Hruft;
    settings.save(desktop.configPath);
    MainWindow window(nullptr, desktop);
    window.show();
    auto buttons = window.findChildren<QPushButton*>();
    auto edit = std::find_if(buttons.begin(), buttons.end(), [](auto* button) {
        return button->text() == QString("设置");
    });
    QVERIFY(edit != buttons.end());
    bool modeAvailable = false;
    for (bool save : {false, true}) {
        QTimer::singleShot(0, &window, [&, save] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* mode = dialog->findChild<QComboBox*>("fileTransport");
            auto* controls = dialog->findChild<QDialogButtonBox*>();
            if (!mode || !controls) {
                dialog->reject();
                return;
            }
            modeAvailable = mode->isEnabled() && mode->currentIndex() == (hruftAvailable() ? 1 : 0) &&
                mode->model()->index(1, 0).flags().testFlag(Qt::ItemIsEnabled) == hruftAvailable() &&
                mode->model()->index(0, 0).flags().testFlag(Qt::ItemIsEnabled);
            mode->setCurrentIndex(0);
            controls->button(save ? QDialogButtonBox::Save : QDialogButtonBox::Cancel)->click();
        });
        (*edit)->click();
        QVERIFY(modeAvailable);
        QCOMPARE(Settings::load(desktop.configPath).transfer.transport,
                 save ? FileTransport::Tcp : FileTransport::Hruft);
    }
    QVERIFY(!fs::exists(settings.destination));
}

void GuiTest::settingsAndListenerRecovery()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    DesktopServices desktop;
    desktop.configPath = root / "settings.ini";
    desktop.discover = false;
    desktop.loopbackOnly = true;
    Settings settings;
    settings.device = {randomId(), "设备设置测试", "127.0.0.1", 0, 0};
    settings.destination = root / "inbox";
    settings.history_path = root / "history.db";
    settings.transfer.key = randomBytes(32);
    settings.transfer.loopback_only = true;
    TransferManager busy(settings.device, settings.transfer);
    TransferManager other(settings.device, settings.transfer);
    busy.listen(root / "reserve", true);
    other.listen(root / "reserve-2", true);
    settings.device.tcp_port = busy.port();
    settings.save(desktop.configPath);
    TestWindow window(nullptr, desktop);
    window.show();
    auto* status = window.findChild<QLabel*>("connectionStatus");
    QVERIFY(status && status->text().contains("离线"));
    const auto buttons = window.findChildren<QPushButton*>();
    auto refresh = std::find_if(buttons.begin(), buttons.end(), [](auto* b) { return b->text() == "刷新"; });
    auto edit = std::find_if(buttons.begin(), buttons.end(), [](auto* b) { return b->text() == "设置"; });
    QVERIFY(refresh != buttons.end() && edit != buttons.end());
    busy.stop();
    (*refresh)->click();
    QVERIFY(status->text().contains(QString::number(settings.device.tcp_port)));
    QVERIFY(status->text().contains("仅 IP 直连"));
    for (bool invalidName : {true, false}) {
        QString warning;
        QTimer::singleShot(0, &window, [&, invalidName] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* name = dialog->findChild<QLineEdit*>("deviceName");
            auto* destination = dialog->findChild<QLineEdit*>("receiveDestination");
            auto* port = dialog->findChild<QSpinBox*>();
            auto* controls = dialog->findChild<QDialogButtonBox*>();
            if (!name || !destination || !port || !controls) {
                dialog->reject();
                return;
            }
            destination->setText(temporary.filePath("not-created"));
            if (invalidName) name->clear();
            else port->setValue(other.port());
            QTimer::singleShot(0, dialog, [&warning] {
                if (auto* popup = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    warning = popup->text();
                    popup->accept();
                }
            });
            controls->button(QDialogButtonBox::Save)->click();
            dialog->reject();
        });
        (*edit)->click();
        QVERIFY(!warning.isEmpty());
        if (!invalidName) QVERIFY(warning.contains("已恢复原服务配置"));
        QVERIFY(!fs::exists(root / "not-created"));
        QCOMPARE(Settings::load(desktop.configPath).device.tcp_port, settings.device.tcp_port);
        QVERIFY(status->text().contains(QString::number(settings.device.tcp_port)));
    }
}

namespace {
struct Preview {
    QString target, endpoint, summary, note, firstName, remainder, refreshed;
    int rows = 0;
    bool ready = false, canSend = false, cancelDefault = false;
};

// Exercise the same modal dialog and its buttons as a real user, including
// waiting for metadata on the pool. Keep assertions outside the nested loop.
Preview drivePreview(TestWindow& window, const std::function<void()>& trigger, bool accept,
                     const std::function<void()>& beforeClick = {})
{
    Preview value;
    QTimer poll;
    QElapsedTimer elapsed;
    elapsed.start();
    QObject::connect(&poll, &QTimer::timeout, &window, [&] {
        auto* dialog = window.findChild<QDialog*>("fileSendPreview");
        if (!dialog) return;
        if (elapsed.elapsed() > 4000) {
            dialog->reject();
            return;
        }
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        auto* list = dialog->findChild<QTableWidget*>("previewFiles");
        if (!buttons || !list || !list->item(0, 1)) return;
        auto label = [dialog](const char* name) {
            auto* item = dialog->findChild<QLabel*>(QString::fromLatin1(name));
            return item ? item->text() : QString();
        };
        if (value.ready) {
            // A changed file must stay in the dialog until a new decision.
            if (label("previewNote").contains("已刷新预览")) {
                value.refreshed = label("previewSummary");
                buttons->button(QDialogButtonBox::Cancel)->click();
            }
            return;
        }
        value.target = label("sectionTitle");
        value.endpoint = label("previewEndpoint");
        value.summary = label("previewSummary");
        value.note = label("previewNote");
        value.remainder = label("previewRemainder");
        value.rows = list->rowCount();
        value.firstName = list->item(0, 0)->text();
        auto* send = buttons->button(QDialogButtonBox::Ok);
        auto* cancel = buttons->button(QDialogButtonBox::Cancel);
        value.canSend = send->isEnabled();
        value.cancelDefault = cancel->isDefault();
        value.ready = true;
        if (beforeClick) beforeClick();
        (accept && value.canSend ? send : cancel)->click();
    });
    poll.start(15);
    trigger();
    return value;
}
}

void GuiTest::previewSelectedFiles()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    Settings settings;
    settings.device = {randomId(), "本机", "127.0.0.1", 0, 0};
    settings.destination = root / "inbox";
    settings.history_path = root / "history.db";
    settings.transfer.key = randomBytes(32);
    settings.transfer.loopback_only = true;
    {
        TransferManager reserve(settings.device, settings.transfer);
        reserve.listen(settings.destination, true);
        settings.device.tcp_port = reserve.port();
    }
    DesktopServices desktop;
    desktop.configPath = root / "settings.ini";
    desktop.loopbackOnly = true;
    desktop.discover = false;
    settings.save(desktop.configPath);
    QStringList selection;
    desktop.chooseFiles = [&](QWidget*) { return selection; };
    DeviceInfo peer{randomId(), "测试接收端", "127.0.0.1", 0, 0};
    std::atomic<int> requests{0};
    TransferCallbacks callbacks;
    callbacks.accept = [&](const ReceiveRequest&) { ++requests; return true; };
    TransferManager receiver(peer, settings.transfer, callbacks);
    receiver.listen(root / "receiver");
    peer.tcp_port = receiver.port();
    peer.last_seen_ms = nowMs();
    TestWindow window(nullptr, desktop);
    window.show();
    auto* devices = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    QVERIFY(devices);
    devices->found(peer);
    devices->setCurrentRow(0);
    auto actions = window.findChildren<QAction*>();
    auto fileAction = std::find_if(actions.begin(), actions.end(), [](auto* item) {
        return item->text() == "发送文件";
    });
    QVERIFY(fileAction != actions.end() && (*fileAction)->isEnabled());
    auto choose = [&] { (*fileAction)->trigger(); };
    for (int i = 0; i < 14; ++i) {
        QFile file(temporary.filePath(QString("测试文件 %1.txt").arg(i)));
        QVERIFY(file.open(QIODevice::WriteOnly));
        if (i == 0 || i == 13) QCOMPARE(file.write("1234"), 4);
        selection << file.fileName();
    }
    const auto original = selection;
    const auto many = drivePreview(window, choose, false);
    QVERIFY(many.ready && many.canSend && many.cancelDefault);
    QVERIFY(many.target.contains("测试接收端"));
    QVERIFY(many.endpoint.contains("127.0.0.1:" + QString::number(peer.tcp_port)));
    QVERIFY(many.summary.contains("14 个文件"));
    QVERIFY(many.summary.contains(QLocale().formattedDataSize(8)));
    QCOMPARE(many.rows, 12);
    QCOMPARE(many.firstName, QString("测试文件 0.txt"));
    QVERIFY(many.remainder.contains("另有 2 项"));
    QVERIFY(window.statusBar()->currentMessage().contains("已取消"));
    selection = {temporary.path()};
    const auto folder = drivePreview(window, choose, false);
    QVERIFY(folder.ready && !folder.canSend && folder.note.contains("文件夹"));
    selection = {original.first(), temporary.filePath("缺失.txt")};
    const auto missing = drivePreview(window, choose, false);
    QVERIFY(missing.ready && !missing.canSend && missing.note.contains("缺失.txt"));
    QVERIFY(missing.summary.contains("总大小未知"));
    QVERIFY(missing.summary.contains(QLocale().formattedDataSize(4)));
    selection = {original.first(), original.first()};
    const auto duplicate = drivePreview(window, choose, false);
    QVERIFY(duplicate.ready && !duplicate.canSend && duplicate.note.contains("同名"));
    selection = original;
    bool appended = false;
    const auto resized = drivePreview(window, choose, true, [&] {
        QFile last(original.last()); // outside the first 12 visible names
        appended = last.open(QIODevice::Append) && last.write("updated") == 7;
    });
    QVERIFY(appended && resized.refreshed.contains(QLocale().formattedDataSize(15)));
    const auto retimed = drivePreview(window, choose, true, [&] {
        const auto path = fs::u8path(original.first().toStdString());
        fs::last_write_time(path, fs::last_write_time(path) - std::chrono::seconds(10));
    });
    QVERIFY(retimed.refreshed.contains(QLocale().formattedDataSize(15)));
    QCOMPARE(requests.load(), 0);
    selection = {original.at(1)};
    const auto changed = drivePreview(window, choose, true, [&] {
        auto moved = peer;
        moved.tcp_port = peer.tcp_port == 45679 ? 45680 : 45679;
        devices->found(moved);
    });
    QVERIFY(changed.ready && changed.canSend);
    QVERIFY(changed.summary.contains(QLocale().formattedDataSize(0)));
    QVERIFY(window.statusBar()->currentMessage().contains("地址已变化"));
    QCOMPARE(requests.load(), 0);
    const auto* queue = window.findChild<QTableWidget*>("transferPanel");
    QVERIFY(queue);
    QCOMPARE(queue->rowCount(), 0);
    devices->found(peer);
    selection = {original.first()};
    const auto confirmed = drivePreview(window, choose, true, [&] { selection = {original.last()}; });
    QVERIFY(confirmed.ready && confirmed.canSend);
    QTRY_COMPARE_WITH_TIMEOUT(requests.load(), 1, 5000);
    auto hasReceived = [&](const QString& path) {
        const auto name = fs::u8path(path.toStdString()).filename();
        for (const auto& entry : fs::directory_iterator(root / "receiver")) {
            if (entry.path().filename().u8string().front() == '.') continue;
            if (fs::is_regular_file(entry.path() / name)) return true;
        }
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(hasReceived(original.first()), 5000);
    QVERIFY(!hasReceived(original.last()));
}

void GuiTest::hruftPeerOnDiscoveryPort()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    DesktopServices desktop;
    desktop.configPath = root / "settings.ini";
    desktop.discover = false;
    desktop.loopbackOnly = true;
    Settings settings;
    settings.device = {randomId(), "弱网端口测试", "127.0.0.1", 0, 0};
    settings.destination = root / "inbox";
    settings.history_path = root / "history.db";
    settings.transfer.key = randomBytes(32);
    settings.transfer.loopback_only = true;
    settings.transfer.transport = FileTransport::Hruft;
    {
        TransferManager reserve(settings.device, settings.transfer);
        reserve.listen(root / "reserve", true);
        settings.device.tcp_port = reserve.port();
    }
    settings.save(desktop.configPath);
    TestWindow window(nullptr, desktop);
    window.show();
    auto* modeLabel = window.findChild<QLabel*>("modeLabel");
    auto* devices = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    QVERIFY(modeLabel && devices);
    // A normal peer keeps HRUFT usable; a peer on the discovery port must say so, not claim HRUFT is missing.
    devices->found({randomId(), "普通对端", "127.0.0.1", 45680, nowMs()});
    devices->setCurrentRow(0);
    const auto normal = modeLabel->text();
    devices->found({randomId(), "同端口对端", "127.0.0.1", Discovery::kDiscoveryPort, nowMs()});
    devices->setCurrentRow(1);
    if (hruftAvailable()) {
        QVERIFY(modeLabel->text().contains("45678"));
        QVERIFY(!modeLabel->text().contains("HRUFT 不可用"));
        QVERIFY(modeLabel->text() != normal);
    }
}

void GuiTest::dragFileAndAcceptClipboard()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    const auto config = root / "settings.ini";
    const auto key = randomBytes(32);
    TransferOptions options{key, true, chunkSize, 1};
    options.loopback_only = true;

    Settings settings;
    settings.device = {randomId(), "图形界面测试", "127.0.0.1", 0, 0};
    settings.transfer = options;
    settings.destination = root / "gui-inbox";
    settings.history_path = root / "history.db";
    {
        TransferManager reserve(settings.device, options);
        reserve.listen(root / "temp-inbox");
        settings.device.tcp_port = reserve.port();
    }
    settings.save(config);

    DeviceInfo peer{randomId(), "配对设备", "127.0.0.1", 0, 0};
    std::atomic<bool> receivedFile{false};
    std::atomic<bool> receivedClipboard{false};
    TransferCallbacks callbacks;
    callbacks.accept = [](const ReceiveRequest&) { return true; };
    callbacks.finished = [&](const TransferRecord& record) {
        if (record.direction == "recv" && record.file_count == 1 && record.status == "ok")
            receivedFile = true;
    };
    callbacks.clipboard = [&](const DeviceInfo&, const std::string& text) {
        receivedClipboard = text == "从界面发送";
    };
    TransferManager manager(peer, options, callbacks);
    manager.listen(root / "peer-inbox");
    peer.tcp_port = manager.port();
    std::optional<QString> clipboard;
    bool clipboardWritable = true;
    DesktopServices desktop;
    desktop.configPath = config;
    desktop.discover = false;
    desktop.loopbackOnly = true;
    desktop.confirmationTimeout = std::chrono::seconds(2);
    std::function<void()> duringRead;
    desktop.readClipboard = [&](QWidget&) {
        if (duringRead) duringRead();
        return clipboard;
    };
    desktop.writeClipboard = [&](QWidget&, const QString& text) {
        if (clipboardWritable) clipboard = text;
        return clipboardWritable;
    };
    desktop.chooseFiles = [&](QWidget* parent) {
        auto* list = dynamic_cast<DeviceListWidget*>(parent->findChild<QListWidget*>("deviceList"));
        auto changed = peer;
        changed.tcp_port = peer.tcp_port == 45680 ? 45681 : 45680;
        list->found(changed);
        return QStringList{temporary.filePath("资料 2026.txt")};
    };
    TestWindow window(nullptr, desktop);
    window.show();
    auto* devices = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    QVERIFY(devices);
    // Slot release must not rely on the old half-second device maintenance timer.
    for (auto* timer : window.findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly))
        if (timer->interval() == 500) timer->stop();
    devices->found({"probe-" + randomId(), "诊断", "127.0.0.1", peer.tcp_port, nowMs()});
    QCOMPARE(devices->count(), 0);
    peer.last_seen_ms = nowMs();
    devices->found(peer);
    QCOMPARE(devices->count(), 1);
    devices->setCurrentRow(0);

    QFile file(temporary.filePath("资料 2026.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("drag and drop"), 13);
    file.close();
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(file.fileName())});
    const auto actions = window.findChildren<QAction*>();
    const auto fileAction = std::find_if(actions.begin(), actions.end(), [](QAction* value) {
        return value->text() == "发送文件";
    });
    QVERIFY(fileAction != actions.end());
    (*fileAction)->trigger();
    QVERIFY(window.statusBar()->currentMessage().contains("地址已变化"));
    devices->found(peer);
    QDragEnterEvent move(QPoint(10, 10), Qt::MoveAction, &mime, Qt::LeftButton, Qt::ShiftModifier);
    window.dragEnterEvent(&move);
    QVERIFY(!move.isAccepted());
    QDropEvent moveDrop(QPointF(10, 10), Qt::MoveAction, &mime, Qt::LeftButton, Qt::ShiftModifier);
    window.dropEvent(&moveDrop);
    QVERIFY(!moveDrop.isAccepted());
    QDragEnterEvent copy(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    window.dragEnterEvent(&copy);
    QVERIFY(copy.isAccepted());
    QCOMPARE(copy.dropAction(), Qt::CopyAction);
    const auto both = Qt::MoveAction | Qt::CopyAction;
    QDragEnterEvent drag(QPoint(10, 10), both, &mime, Qt::LeftButton, Qt::ShiftModifier);
    window.dragEnterEvent(&drag);
    QVERIFY(drag.isAccepted());
    QCOMPARE(drag.dropAction(), Qt::CopyAction);
    QDropEvent cancelled(QPointF(10, 10), both, &mime, Qt::LeftButton, Qt::ShiftModifier);
    const auto declined = drivePreview(window, [&] { window.dropEvent(&cancelled); }, false);
    QVERIFY(declined.ready && declined.canSend && !cancelled.isAccepted());
    QVERIFY(!receivedFile.load());
    QDropEvent drop(QPointF(10, 10), both, &mime, Qt::LeftButton, Qt::ShiftModifier);
    const auto preview = drivePreview(window, [&] { window.dropEvent(&drop); }, true);
    QVERIFY(preview.ready && preview.canSend);
    QCOMPARE(preview.firstName, QString("资料 2026.txt"));
    QVERIFY(preview.summary.contains(QLocale().formattedDataSize(13)));
    QVERIFY(drop.isAccepted());
    QCOMPARE(drop.dropAction(), Qt::CopyAction);
    QDropEvent full(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    window.dropEvent(&full);
    QVERIFY(!full.isAccepted());
    QTRY_VERIFY_WITH_TIMEOUT(receivedFile.load(), 5000);
    fs::path received;
    for (const auto& entry : fs::directory_iterator(root / "peer-inbox")) {
        const auto candidate = entry.path() / fs::u8path("资料 2026.txt");
        if (fs::is_regular_file(candidate)) {
            received = candidate;
            break;
        }
    }
    QVERIFY(!received.empty());
    QVERIFY(sha256File(received) == sha256File(fs::u8path(file.fileName().toStdString())));

    clipboard = QString("从界面发送");
    const auto action = std::find_if(actions.begin(), actions.end(), [](QAction* value) {
        return value->text() == "发送剪贴板";
    });
    QVERIFY(action != actions.end());
    QTRY_VERIFY_WITH_TIMEOUT((*action)->isEnabled(), 5000);
    duringRead = [&] {
        auto changed = peer;
        changed.tcp_port = peer.tcp_port == 45680 ? 45681 : 45680;
        devices->found(changed);
    };
    (*action)->trigger();
    QVERIFY(window.statusBar()->currentMessage().contains("地址已变化"));
    QVERIFY(!receivedClipboard.load());
    duringRead = {};
    devices->found(peer);
    (*action)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(receivedClipboard.load(), 5000);

    auto reply = std::async(std::launch::async, [&] {
        return manager.sendClipboard(settings.device, "来自对端的剪贴板");
    });
    QMessageBox* prompt = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((prompt = window.findChild<QMessageBox*>("incomingRequest")), 5000);
    QTest::mouseClick(prompt->button(QMessageBox::Yes), Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(clipboard == QString("来自对端的剪贴板"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(reply.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 5000);
    QVERIFY(reply.get().status == "ok");

    QTRY_VERIFY_WITH_TIMEOUT(!window.findChild<QMessageBox*>("incomingRequest"), 3000);
    // Queueing time counts towards the same deadline. Do not pump the UI
    // until the worker has already timed out.
    auto expired = std::async(std::launch::async, [&] {
        return manager.sendClipboard(settings.device, "过期请求");
    });
    QVERIFY(expired.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    QVERIFY(expired.get().status != "ok");
    QCoreApplication::processEvents();
    QVERIFY(!window.findChild<QMessageBox*>("incomingRequest"));
    clipboardWritable = false;
    auto refused = std::async(std::launch::async, [&] {
        return manager.sendClipboard(settings.device, "写失败");
    });
    QTRY_VERIFY_WITH_TIMEOUT((prompt = window.findChild<QMessageBox*>("incomingRequest")), 5000);
    QTest::mouseClick(prompt->button(QMessageBox::Yes), Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(refused.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 5000);
    QVERIFY(refused.get().status != "ok");
    QVERIFY(clipboard == QString("来自对端的剪贴板"));
    auto* tabs = window.findChild<QTabWidget*>("activityTabs");
    auto* history = window.findChild<QTableWidget*>("historyView");
    QVERIFY(tabs && history);
    tabs->setCurrentIndex(1);
    QTRY_VERIFY_WITH_TIMEOUT(history->rowCount() >= 4, 5000);
    // No discovered peer remains. Exercise the manual direct path independently.
    devices->clearDevices();
    const auto buttons = window.findChildren<QPushButton*>();
    const auto direct = std::find_if(buttons.begin(), buttons.end(), [](QPushButton* button) {
        return button->text() == QString("＋ IP 直连");
    });
    QVERIFY(direct != buttons.end());
    bool filled = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* address = dialog->findChild<QLineEdit*>("directAddress");
        auto* port = dialog->findChild<QSpinBox*>();
        auto* controls = dialog->findChild<QDialogButtonBox*>();
        if (!address || !port || !controls) {
            dialog->reject();
            return;
        }
        address->setText("127.0.0.1");
        port->setValue(manager.port());
        filled = true;
        controls->button(QDialogButtonBox::Ok)->click();
    });
    (*direct)->click();
    QVERIFY(filled);
    QVERIFY(devices->currentItem());
    QVERIFY(devices->currentItem()->text().contains("127.0.0.1"));
    receivedClipboard = false;
    clipboard = QString("从界面发送");
    QTRY_VERIFY_WITH_TIMEOUT((*action)->isEnabled(), 5000);
    (*action)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(receivedClipboard.load(), 5000);
}

QTEST_MAIN(GuiTest)
#include "test_gui.moc"
