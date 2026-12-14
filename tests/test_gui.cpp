#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include "core/TcpSocket.h"
#include "core/Crypto.h"
#include "core/Settings.h"
#include "core/Transfer.h"
#include "gui/MainWindow.h"
#include "gui/DeviceListWidget.h"
#include "gui/TransferPanel.h"
#include "gui/HistoryView.h"
#include "gui/FileSendPreview.h"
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
#include <QPointer>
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
    void endpointSelection();
    void conflictingIdentities();
    void confirmDirectIdentity();
    void unpairedDragHint();
    void transferDiagnosticTarget();
    void connectionDiagnosis();
    void cancelConnectionDiagnosis();
    void directPeerStaysPinned();
    void incomingAnswersAndClipboardText();
    void historyRefresh();
    void queueRetentionAndContentTypes();
    void legacyTransport();
    void settingsAndListenerRecovery();
    void historyAndSettings_data();
    void historyAndSettings();
    void cancelPreviewRecheck();
    void previewSelectedFiles();
    void hruftPeerOnDiscoveryPort();
    void dragFileAndAcceptClipboard();
};

void GuiTest::connectionDiagnosis()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto root = fs::u8path(dir.path().toStdString());
    DesktopServices desktop;
    desktop.configPath = root / "lsxt.ini";
    desktop.discover = false;
    desktop.loopbackOnly = true;
    QString copied;
    desktop.writeClipboard = [&](QWidget&, const QString& text) { copied = text; return true; };
    desktop.readClipboard = [](QWidget&) { return QString("private clipboard"); };
    Settings local;
    local.device = {randomId(), "sender", "127.0.0.1", 0, 0};
    local.transfer.key = randomBytes(32);
    local.transfer.loopback_only = true;
    local.destination = root / "local";
    local.history_path = root / "profile.db";
    {
        auto reserve = TcpSocket::listener(0, BindScope::Loopback);
        local.device.tcp_port = reserve.localPort();
    }
    local.save(desktop.configPath);
    TestWindow window(nullptr, desktop);
    window.show();
    auto* list = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    auto* check = window.findChild<QAction*>("checkConnection");
    auto* queue = window.findChild<QTableWidget*>("transferPanel");
    QVERIFY(list && check && queue && !check->isEnabled());

    DeviceInfo peer{randomId(), "private-peer-name", "127.0.0.1", 0, nowMs()};
    std::atomic<int> offers{0};
    TransferCallbacks callbacks;
    callbacks.accept = [&](const ReceiveRequest&) { ++offers; return false; };
    callbacks.clipboard = [](const DeviceInfo&, const std::string&) {};
    // A protocol response should NOT claim key agreement, even when both run our code.
    auto other = local.transfer;
    other.key = randomBytes(32);
    TransferManager receiver(peer, other, callbacks);
    receiver.listen(root / "remote", true);
    peer.tcp_port = receiver.port();
    list->found(peer);
    list->setCurrentRow(0);
    QVERIFY(check->isEnabled());
    auto dialog = [&] { return window.findChild<QDialog*>("diagnosticDialog"); };
    QVERIFY(!dialog());
    const auto visibleButtons = window.findChildren<QPushButton*>();
    auto launch = std::find_if(visibleButtons.begin(), visibleButtons.end(), [](QPushButton* b) {
        return b->text() == "测试连接";
    });
    QVERIFY(launch != visibleButtons.end() && (*launch)->isVisible() && (*launch)->isEnabled());
    QTest::mouseClick(*launch, Qt::LeftButton);
    QVERIFY(dialog() && !check->isEnabled());
    auto* report = dialog()->findChild<QLabel*>("diagnosticReport");
    auto* copy = dialog()->findChild<QPushButton*>("copyDiagnostic");
    QVERIFY(report && copy && !copy->isEnabled());
    auto changed = peer;
    changed.tcp_port = peer.tcp_port == 45679 ? 45680 : 45679;
    list->found(changed);
    QTRY_VERIFY_WITH_TIMEOUT(copy->isEnabled(), 4000);
    QVERIFY(report->text().contains("challenge_ok"));
    QVERIFY(report->text().contains("共享密钥"));
    QVERIFY(report->text().contains("HRUFT"));
    QVERIFY(report->text().contains("127.0.0.1:" + QString::number(peer.tcp_port)));
    QVERIFY(copied.isEmpty());
    copy->click();
    QCOMPARE(copied, report->text());
    QVERIFY(!copied.contains("private-peer-name"));
    QVERIFY(!copied.contains(QString::fromStdString(keyToBase64(local.transfer.key))));
    dialog()->close();
    QTRY_VERIFY_WITH_TIMEOUT(!dialog(), 1000);
    QCOMPARE(queue->rowCount(), 0);
    QVERIFY(!fs::exists(local.history_path) && !fs::exists(root / "remote"));

    // A real send with those keys fails authentication. Keep the failed task actionable.
    list->found(peer);
    const auto actions = window.findChildren<QAction*>();
    auto send = std::find_if(actions.begin(), actions.end(), [](QAction* a) {
        return a->text() == "发送剪贴板";
    });
    QVERIFY(send != actions.end() && (*send)->isEnabled());
    (*send)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(queue->rowCount() == 1 && queue->item(0, 3) &&
                              !queue->item(0, 3)->data(Qt::UserRole).toString().isEmpty(), 5000);
    const auto failure = queue->item(0, 3)->data(Qt::UserRole).toString();
    QVERIFY2(failure.contains("auth_incomplete"), qPrintable(failure));
    QVERIFY(failure.contains("排查建议"));
    QVERIFY(!failure.contains("private") && !failure.contains(QString::fromStdString(keyToBase64(local.transfer.key))));
    auto* summary = window.findChild<QLabel*>("failureSummary");
    QVERIFY(summary && summary->isVisible() && !summary->text().isEmpty());
    const auto buttons = window.findChildren<QPushButton*>();
    const auto details = std::find_if(buttons.begin(), buttons.end(), [](QPushButton* b) {
        return b->text() == "查看诊断";
    });
    QVERIFY(details != buttons.end() && (*details)->isVisible());
    (*details)->click();
    QVERIFY(dialog());
    QCOMPARE(dialog()->findChild<QLabel*>("diagnosticReport")->text(), failure);
    dialog()->findChild<QPushButton*>("copyDiagnostic")->click();
    QCOMPARE(copied, failure);
    dialog()->reject();
    QTRY_VERIFY_WITH_TIMEOUT(!dialog(), 1000);
    const auto position = queue->visualItemRect(queue->item(0, 1)).center();
    QTest::mouseClick(queue->viewport(), Qt::LeftButton, Qt::NoModifier, position);
    if (!dialog()) QTest::mouseDClick(queue->viewport(), Qt::LeftButton, Qt::NoModifier, position);
    QVERIFY(dialog());
    QCOMPARE(dialog()->findChild<QLabel*>("diagnosticReport")->text(), failure);
    dialog()->reject();
    QTRY_VERIFY_WITH_TIMEOUT(!dialog(), 1000);
    QCOMPARE(offers.load(), 0);

    // A receiver gets a separate local warning, not an authenticated sender, offer or row.
    const auto previous = summary->text();
    auto reverse = std::async(std::launch::async, [&] {
        return receiver.sendClipboard(local.device, "private clipboard");
    });
    QTRY_VERIFY_WITH_TIMEOUT(summary->text() != previous, 4000);
    QTRY_VERIFY_WITH_TIMEOUT(reverse.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 4000);
    QVERIFY(reverse.get().status != "ok");
    QCOMPARE(queue->rowCount(), 1);
    QVERIFY(!window.findChild<QMessageBox*>("incomingRequest"));
    (*details)->click();
    QVERIFY(dialog());
    const auto receiverReport = dialog()->findChild<QLabel*>("diagnosticReport")->text();
    QVERIFY2(receiverReport.contains("auth_failed"), qPrintable(receiverReport));
    QVERIFY(!receiverReport.contains("private") && !receiverReport.contains("127.0.0.1"));
    dialog()->reject();
    QTRY_VERIFY_WITH_TIMEOUT(!dialog(), 1000);

    // Use the same now-stopped endpoint via manual connection, without any discovery.
    receiver.stop();
    list->clearDevices();
    list->addDirect({"", "IP 直连", peer.ip, peer.tcp_port, 0});
    QVERIFY(check->isEnabled());
    check->trigger();
    QVERIFY(dialog());
    report = dialog()->findChild<QLabel*>("diagnosticReport");
    QVERIFY(report);
    QTRY_VERIFY_WITH_TIMEOUT(report->text().contains("refused"), 4000);
    QVERIFY(report->text().contains("监听"));
    QCOMPARE(queue->rowCount(), 1);
}

void GuiTest::cancelConnectionDiagnosis()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    DesktopServices desktop;
    desktop.configPath = fs::u8path(dir.filePath("unpaired.ini").toStdString());
    desktop.discover = false;
    desktop.loopbackOnly = true;
    auto listener = TcpSocket::listener(0, BindScope::Loopback);
    auto window = std::make_unique<TestWindow>(nullptr, desktop);
    window->show();
    auto* list = dynamic_cast<DeviceListWidget*>(window->findChild<QListWidget*>("deviceList"));
    auto* check = window->findChild<QAction*>("checkConnection");
    QVERIFY(list && check);
    list->addDirect({"", "IP 直连", "127.0.0.1", listener.localPort(), 0});
    QVERIFY(check->isEnabled());
    // A connected socket with no handshake reply must not block the UI thread.
    QElapsedTimer elapsed;
    elapsed.start();
    check->trigger();
    auto* dialog = window->findChild<QDialog*>("diagnosticDialog");
    QVERIFY(dialog && !check->isEnabled());
    QTimer::singleShot(25, dialog, &QDialog::reject);
    QTRY_VERIFY_WITH_TIMEOUT(check->isEnabled(), 1500);
    QVERIFY(elapsed.elapsed() < 2000);
    QVERIFY(!window->findChild<QDialog*>("diagnosticDialog"));
    check->trigger();
    QVERIFY(!check->isEnabled());
    QTest::qWait(40);
    elapsed.restart();
    window.reset();
    QVERIFY(elapsed.elapsed() < 2000);
    QCoreApplication::processEvents();
}

void GuiTest::endpointSelection()
{
    DeviceListWidget list;
    DeviceInfo a{"same", "设备", "127.0.0.1", 45679, nowMs()};
    auto b = a;
    b.ip = "127.0.0.2";
    list.found(a);
    list.setCurrentRow(0);
    auto* chosen = list.currentItem();
    for (int i = 0; i < 20; ++i) {
        list.found(i % 2 ? a : b);
        QVERIFY(list.selectedDevice() && list.selectedDevice()->ip == a.ip);
        QCOMPARE(list.currentItem(), chosen);
    }
    QCOMPARE(list.count(), 2);
    auto c = a;
    ++c.tcp_port;
    list.found(c);
    QCOMPARE(list.count(), 3);
    QVERIFY(list.selectedDevice() && list.selectedDevice()->tcp_port == a.tcp_port);
    a.last_seen_ms = nowMs() - 10000;
    list.found(a);
    list.removeExpired();
    QCOMPARE(list.count(), 2);
    QVERIFY(!list.selectedDevice());
    list.setCurrentRow(0);
    QVERIFY(list.selectedDevice() && list.selectedDevice()->ip == b.ip);
}

void GuiTest::conflictingIdentities()
{
    DeviceListWidget list;
    DeviceInfo old{"aaa", "同名", "127.0.0.1", 45679, nowMs() - 3500};
    auto next = old;
    next.device_id = "zzz";
    next.last_seen_ms = nowMs();
    list.found(old);
    list.setCurrentRow(0);
    list.found(next);
    // A different ID must neither inherit the selection nor replace the original pin.
    QVERIFY(!list.selectedDevice());
    list.setCurrentRow(1);
    QVERIFY(!list.addDirect({"", "IP 直连", old.ip, old.tcp_port, 0}));
    QVERIFY(!list.selectedDevice());
    QCOMPARE(list.count(), 2);
    QVERIFY(list.item(1)->text().contains("待核对"));
    QVERIFY(!list.confirmIdentity(old));
    old.last_seen_ms = nowMs() - 10000;
    list.found(old);
    list.removeExpired();
    QCOMPARE(list.count(), 1);
    QVERIFY(!list.selectedDevice()); // expiry isn't identity verification
    QVERIFY(list.confirmIdentity(next));
    QVERIFY(list.selectedDevice() && list.selectedDevice()->device_id == next.device_id);
    list.found(old);
    QVERIFY(!list.selectedDevice()); // a new conflict requires a fresh decision
}

void GuiTest::confirmDirectIdentity()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto root = fs::u8path(dir.path().toStdString());
    DesktopServices desktop;
    desktop.configPath = root / "local.ini";
    desktop.discover = false;
    desktop.loopbackOnly = true;
    desktop.readClipboard = [](QWidget&) { return QString("local sample"); };
    Settings local;
    local.device = {randomId(), "sender", "127.0.0.1", 0, 0};
    local.transfer.key = randomBytes(32);
    local.transfer.loopback_only = true;
    local.destination = root / "in";
    local.history_path = root / "history.db";
    {
        auto reserve = TcpSocket::listener(0, BindScope::Loopback);
        local.device.tcp_port = reserve.localPort();
    }
    local.save(desktop.configPath);
    TestWindow window(nullptr, desktop);
    window.show();
    DeviceInfo current{randomId(), "remote", "127.0.0.1", 0, nowMs()};
    std::atomic<int> applied{0};
    TransferCallbacks callbacks;
    callbacks.accept = [](const ReceiveRequest&) { return true; };
    callbacks.clipboard = [&](const DeviceInfo&, const std::string& text) {
        if (text == "local sample") ++applied;
    };
    TransferManager receiver(current, local.transfer, callbacks);
    receiver.listen(root / "remote", true);
    current.tcp_port = receiver.port();
    auto old = current;
    old.device_id = "000-old";
    auto* list = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    auto findButton = [&](const QString& text) -> QPushButton* {
        for (auto* button : window.findChildren<QPushButton*>())
            if (button->text() == text) return button;
        return nullptr;
    };
    auto* confirm = findButton("核对身份");
    auto* forget = findButton("移除直连");
    auto* send = findButton("发送剪贴板");
    QVERIFY(list && confirm && forget && send);
    QVERIFY(list->addDirect(old));
    list->found(current);
    list->setCurrentRow(1);
    QVERIFY(confirm->isVisible() && !send->isEnabled());
    auto answer = [&](bool agree) {
        bool inspected = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = window.findChild<QMessageBox*>("verifyIdentity");
            if (!dialog) return;
            inspected = dialog->informativeText().contains(QString::fromStdString(current.device_id))
                && dialog->defaultButton() == dialog->button(QMessageBox::Cancel);
            for (auto* button : dialog->buttons()) {
                if (agree && button->text() == "核对一致，固定直连") {
                    button->click();
                    return;
                }
            }
            dialog->reject();
        });
        confirm->click();
        QVERIFY(inspected);
    };
    answer(false);
    QVERIFY(!list->selectedDevice() && !send->isEnabled());
    QCOMPARE(applied.load(), 0);
    answer(true);
    QVERIFY(list->selectedDevice() && list->selectedDevice()->device_id == current.device_id);
    QVERIFY(!confirm->isVisible() && forget->isVisible() && send->isEnabled());
    send->click();
    QTRY_COMPARE_WITH_TIMEOUT(applied.load(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(send->isEnabled(), 5000);
    forget->click();
    QVERIFY(!list->selectedDevice() && !send->isEnabled());
}

void GuiTest::unpairedDragHint()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    DesktopServices desktop;
    desktop.configPath = fs::u8path(dir.filePath("unpaired.ini").toStdString());
    desktop.discover = false;
    desktop.loopbackOnly = true;
    TestWindow window(nullptr, desktop);
    auto* list = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    auto* address = window.findChild<QLabel*>("peerAddress");
    QVERIFY(list && address);
    list->addDirect({"", "IP 直连", "127.0.0.1", 45679, 0});
    QVERIFY(!address->text().contains("可拖入文件发送"));
    QVERIFY(address->text().contains("配置共享密钥"));
    QVERIFY(window.findChild<QAction*>("checkConnection")->isEnabled());
    QMimeData data;
    data.setUrls({QUrl::fromLocalFile(dir.filePath("sample.txt"))});
    QDragEnterEvent drag(QPointF(0, 0), Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
    window.dragEnterEvent(&drag);
    QVERIFY(!drag.isAccepted());
}

void GuiTest::transferDiagnosticTarget()
{
    auto first = TcpSocket::listener(0, BindScope::Loopback);
    auto second = TcpSocket::listener(0, BindScope::Loopback);
    DeviceInfo a{randomId(), "private-peer", "127.0.0.1", first.localPort(), nowMs()};
    DeviceInfo b = a;
    b.tcp_port = second.localPort();
    QVERIFY(a.tcp_port != b.tcp_port);
    first = TcpSocket{};
    second = TcpSocket{};
    TransferOptions opts;
    opts.loopback_only = true;
    opts.key = randomBytes(32);
    opts.transport = FileTransport::Hruft;
    TransferPanel panel;
    TransferCallbacks callbacks;
    callbacks.finished = [&](const TransferRecord& record) { panel.complete(record); };
    TransferManager sender({randomId(), "me", "127.0.0.1", 45679, 0}, opts, callbacks);
    const auto sentA = sender.sendClipboard(a, "private text");
    const auto sentB = sender.sendClipboard(b, "private text");
    QCOMPARE(panel.rowCount(), 2);
    const auto reportA = panel.item(1, 3)->data(Qt::UserRole).toString();
    const auto reportB = panel.item(0, 3)->data(Qt::UserRole).toString();
    QVERIFY(reportA.contains("refused") && reportB.contains("refused"));
    QVERIFY(reportA != reportB);
    QVERIFY(reportA.contains("TCP 127.0.0.1:" + QString::number(a.tcp_port)));
    QVERIFY(reportB.contains("TCP 127.0.0.1:" + QString::number(b.tcp_port)));
    QVERIFY(!reportA.contains("private") && !reportB.contains("private"));
    QCOMPARE(reportA, transferReport(sentA, diagnoseTransfer(sentA)));
    QCOMPARE(reportB, transferReport(sentB, diagnoseTransfer(sentB)));
    // A file preflight error uses the selected file transport even before a packet is sent.
    const auto file = sender.sendFiles(a, {});
    const auto report = transferReport(file, diagnoseTransfer(file));
    QVERIFY(report.contains("HRUFT/UDP 127.0.0.1:" + QString::number(a.tcp_port)));
}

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

void GuiTest::directPeerStaysPinned()
{
    // The same machine can be heard on two NICs; IP 直连 means this specific endpoint.
    for (bool heardFirst : {false, true}) {
        DeviceListWidget devices;
        DeviceInfo first{"one", "设备", "127.0.0.1", 45001, nowMs()};
        if (heardFirst) devices.found(first);
        devices.addDirect({"", "IP 直连", first.ip, first.tcp_port, 0});
        devices.found(first);
        QCOMPARE(devices.count(), 1);
        QVERIFY(devices.selectedDevice() && devices.selectedDevice()->device_id == first.device_id);
        auto other = first;
        other.ip = "127.0.0.2";
        devices.found(other);
        QVERIFY(devices.selectedDevice() && devices.selectedDevice()->ip == first.ip);
        first.last_seen_ms = other.last_seen_ms = nowMs() - 10000;
        devices.found(first);
        devices.found(other);
        devices.removeExpired();
        QCOMPARE(devices.count(), 1);
        QVERIFY(devices.selectedDevice() && devices.selectedDevice()->ip == first.ip);
        auto replacement = first;
        replacement.device_id = "two";
        replacement.last_seen_ms = nowMs();
        devices.found(replacement);
        QVERIFY(!devices.selectedDevice());
        QCOMPARE(devices.count(), 2);
        QVERIFY(devices.currentIsDirect());
        QVERIFY(devices.pendingIdentity() && devices.pendingIdentity()->device_id == "one");
        devices.setCurrentRow(1);
        QVERIFY(!devices.selectedDevice());
        QVERIFY(!devices.confirmIdentity(first));
        QVERIFY(devices.confirmIdentity(replacement));
        QVERIFY(devices.currentIsDirect());
        QCOMPARE(devices.count(), 1);
        QVERIFY(devices.selectedDevice() && devices.selectedDevice()->device_id == "two");
        devices.removeDirect();
        QCOMPARE(devices.count(), 0);
        QVERIFY(!devices.selectedDevice());
    }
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
    file.id = "batch";
    file.file_count = 2;
    file.display_name = "进度%1.txt";
    panel.complete(file);
    QCOMPARE(panel.item(0, 1)->text(), QString("进度%1.txt 等 2 个文件"));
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
    // The path is already valid in the profile. Editing the transport must not rewrite it.
    settings.destination = root / "inbox ";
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
    QVERIFY(Settings::load(desktop.configPath).destination == settings.destination);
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
    auto* devices = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    QVERIFY(devices);
    const DeviceInfo direct{"manual", "手工指定", "127.0.0.1", other.port(), 0};
    devices->addDirect(direct);
    busy.stop();
    (*refresh)->click();
    QVERIFY(status->text().contains(QString::number(settings.device.tcp_port)));
    QVERIFY(status->text().contains("仅 IP 直连"));
    QVERIFY(devices->selectedDevice() && devices->selectedDevice()->device_id == direct.device_id);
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
        QVERIFY(devices->selectedDevice() && devices->selectedDevice()->tcp_port == direct.tcp_port);
    }
}

void GuiTest::historyAndSettings_data()
{
    QTest::addColumn<bool>("inMemory");
    QTest::newRow("preserve-session") << true;
    QTest::newRow("replace-unavailable-source") << false;
}

void GuiTest::historyAndSettings()
{
    QFETCH(bool, inMemory);
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    DesktopServices desktop;
    desktop.configPath = root / "settings.ini";
    desktop.discover = false;
    desktop.loopbackOnly = true;
    desktop.writeClipboard = [](QWidget&, const QString&) { return true; };
    Settings settings;
    settings.device = {randomId(), "接收端", "127.0.0.1", 0, 0};
    settings.destination = root / "inbox";
    settings.history_path = inMemory ? fs::path(":memory:") : root / "old.db";
    settings.auto_accept = true;
    settings.transfer.key = randomBytes(32);
    settings.transfer.loopback_only = true;
    {
        TransferManager reserve(settings.device, settings.transfer);
        reserve.listen(settings.destination, true);
        settings.device.tcp_port = reserve.port();
    }
    settings.save(desktop.configPath);
    MainWindow window(nullptr, desktop);
    window.show();
    auto* tabs = window.findChild<QTabWidget*>("activityTabs");
    auto* history = window.findChild<QTableWidget*>("historyView");
    auto* devices = dynamic_cast<DeviceListWidget*>(window.findChild<QListWidget*>("deviceList"));
    QVERIFY(tabs && history && devices);
    tabs->setCurrentIndex(1);
    const auto buttons = window.findChildren<QPushButton*>();
    const auto edit = std::find_if(buttons.begin(), buttons.end(), [](auto* b) { return b->text() == "设置"; });
    QVERIFY(edit != buttons.end());
    const auto save = [&] {
        bool clicked = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* name = dialog->findChild<QLineEdit*>("deviceName");
            auto* controls = dialog->findChild<QDialogButtonBox*>();
            if (name && controls) {
                name->setText(name->text() + "1");
                QTimer::singleShot(0, dialog, [] {
                    if (auto* warning = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                        warning->reject();
                });
                controls->button(QDialogButtonBox::Save)->click();
                clicked = dialog->result() == QDialog::Accepted;
            }
            if (!clicked) dialog->reject();
        });
        (*edit)->click();
        return clicked;
    };
    DeviceInfo peer{randomId(), "对端", "127.0.0.1", 45679, 0};
    TransferManager sender(peer, settings.transfer);
    devices->addDirect(peer);
    for (int turn = 0; turn < (inMemory ? 2 : 1); ++turn) {
        if (turn == 1) QVERIFY(save()); // Renaming the local machine must not erase its session history.
        auto receipt = std::async(std::launch::async, [&] {
            return sender.sendClipboard(settings.device, "测试");
        });
        QTRY_VERIFY_WITH_TIMEOUT(receipt.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 5000);
        QVERIFY(receipt.get().status == "ok");
        QTRY_COMPARE_WITH_TIMEOUT(history->rowCount(), turn + 1, 3000);
    }
    QVERIFY(devices->selectedDevice() && devices->selectedDevice()->device_id == peer.device_id);

    // An external configuration edit can change the DB during a settings save.
    // If the new file fails to open, rows from the old database must not linger.
    auto changed = Settings::load(desktop.configPath);
    changed.history_path = root; // Existing directory, not a SQLite file.
    changed.transfer.key = randomBytes(32);
    changed.save(desktop.configPath);
    QVERIFY(save());
    QTRY_VERIFY_WITH_TIMEOUT(window.statusBar()->currentMessage().contains("历史记录读取失败"), 3000);
    QCOMPARE(history->rowCount(), 0);
    QVERIFY(!devices->selectedDevice());
}

void GuiTest::cancelPreviewRecheck()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QFile file(temporary.filePath("selected.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    auto files = std::make_shared<FileSendPreview::Paths>();
    files->push_back(fs::u8path(file.fileName().toStdString()));
    FileSendPreview preview({"id", "对端", "127.0.0.1", 45679, 0}, files, nullptr);
    QSignalSpy accepted(&preview, &QDialog::accepted);
    QSignalSpy rejected(&preview, &QDialog::rejected);
    preview.show();
    auto* buttons = preview.findChild<QDialogButtonBox*>();
    QVERIFY(buttons);
    auto* send = buttons->button(QDialogButtonBox::Ok);
    QTRY_VERIFY_WITH_TIMEOUT(send->isEnabled(), 3000);
    send->click();
    QVERIFY(!send->isEnabled());
    buttons->button(QDialogButtonBox::Cancel)->click();
    QCOMPARE(rejected.size(), 1);
    // Drain the queued result before the dialog object goes out of scope.
    QVERIFY(QThreadPool::globalInstance()->waitForDone(3000));
    QCoreApplication::processEvents();
    QCOMPARE(accepted.size(), 0);
    QCOMPARE(preview.result(), int(QDialog::Rejected));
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
        // Another endpoint is a separate candidate; change selection during the preview.
        devices->setCurrentRow(1);
    });
    QVERIFY(changed.ready && changed.canSend);
    QVERIFY(changed.summary.contains(QLocale().formattedDataSize(0)));
    QVERIFY(window.statusBar()->currentMessage().contains("地址已变化"));
    QCOMPARE(requests.load(), 0);
    const auto* queue = window.findChild<QTableWidget*>("transferPanel");
    QVERIFY(queue);
    QCOMPARE(queue->rowCount(), 0);
    devices->found(peer);
    devices->setCurrentRow(0);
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

void GuiTest::incomingAnswersAndClipboardText()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    DesktopServices desktop;
    desktop.configPath = root / "settings.ini";
    desktop.discover = false;
    desktop.loopbackOnly = true;
    desktop.confirmationTimeout = std::chrono::seconds(3);
    QString clipboard = "原内容";
    desktop.writeClipboard = [&](QWidget&, const QString& text) {
        clipboard = text;
        return true;
    };
    Settings settings;
    settings.device = {randomId(), "接收端", "127.0.0.1", 0, 0};
    settings.destination = root / "inbox";
    settings.history_path = root / "history.db";
    settings.transfer.key = randomBytes(32);
    settings.transfer.loopback_only = true;
    {
        TransferManager reserve(settings.device, settings.transfer);
        reserve.listen(settings.destination, true);
        settings.device.tcp_port = reserve.port();
    }
    settings.save(desktop.configPath);
    MainWindow window(nullptr, desktop);
    window.show();
    TransferManager sender({randomId(), "发送端%1", "127.0.0.1", 45679, 0}, settings.transfer);
    const auto start = [&](std::string text) {
        return std::async(std::launch::async, [&, text] {
            return sender.sendClipboard(settings.device, text);
        });
    };
    auto request = [&] { return window.findChild<QMessageBox*>("incomingRequest"); };

    QFile sample(temporary.filePath("sample.txt"));
    QVERIFY(sample.open(QIODevice::WriteOnly));
    sample.close();
    auto declined = std::async(std::launch::async, [&] {
        return sender.sendFiles(settings.device, {root / "sample.txt"});
    });
    QTRY_VERIFY_WITH_TIMEOUT(request(), 5000);
    QPointer<QMessageBox> prompt(request());
    const auto question = prompt->text();
    prompt->button(QMessageBox::No)->click();
    // The timer or stopServices() can still reject a finished box before DeferredDelete.
    bool twice = false;
    try {
        if (prompt) prompt->reject();
    } catch (const std::future_error&) {
        twice = true;
    }
    QTRY_VERIFY_WITH_TIMEOUT(!request(), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(declined.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 5000);
    QVERIFY(declined.get().status != "ok");
    QVERIFY(!twice);
    QVERIFY(question.contains("发送端%1 的 1 个文件"));
    QCOMPARE(clipboard, QString("原内容"));

    const auto expected = QString(QChar(0xfeff)) + QString("有效文本");
    auto valid = start(expected.toStdString());
    QTRY_VERIFY_WITH_TIMEOUT(request(), 5000);
    request()->button(QMessageBox::Yes)->click();
    QTRY_VERIFY_WITH_TIMEOUT(valid.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 5000);
    QVERIFY(valid.get().status == "ok");
    QCOMPARE(clipboard, expected);
    QTRY_VERIFY_WITH_TIMEOUT(!request(), 5000);

    // A truncated UTF-8 character cannot be delivered losslessly as desktop text.
    auto truncated = std::string("未完");
    truncated.pop_back();
    auto invalid = start(truncated);
    QTRY_VERIFY_WITH_TIMEOUT(request(), 5000);
    request()->button(QMessageBox::Yes)->click();
    QTRY_VERIFY_WITH_TIMEOUT(invalid.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 5000);
    QVERIFY(invalid.get().status != "ok");
    QCOMPARE(clipboard, expected);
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
        list->setCurrentRow(1); // explicit switch while a native file dialog processes events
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
    devices->setCurrentRow(0);
    QDragEnterEvent move(QPointF(10, 10), Qt::MoveAction, &mime, Qt::LeftButton, Qt::ShiftModifier);
    window.dragEnterEvent(&move);
    QVERIFY(!move.isAccepted());
    QDropEvent moveDrop(QPointF(10, 10), Qt::MoveAction, &mime, Qt::LeftButton, Qt::ShiftModifier);
    window.dropEvent(&moveDrop);
    QVERIFY(!moveDrop.isAccepted());
    QDragEnterEvent copy(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    window.dragEnterEvent(&copy);
    QVERIFY(copy.isAccepted());
    QCOMPARE(copy.dropAction(), Qt::CopyAction);
    const auto both = Qt::MoveAction | Qt::CopyAction;
    QDragEnterEvent drag(QPointF(10, 10), both, &mime, Qt::LeftButton, Qt::ShiftModifier);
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
        devices->setCurrentRow(1); // explicit switch while reading the clipboard
    };
    (*action)->trigger();
    QVERIFY(window.statusBar()->currentMessage().contains("地址已变化"));
    QVERIFY(!receivedClipboard.load());
    devices->found(peer);
    devices->setCurrentRow(0);
    duringRead = [&] {
        auto renamed = peer;
        renamed.name = "新设备名";
        devices->found(renamed);
    };
    window.statusBar()->clearMessage();
    (*action)->trigger();
    QVERIFY(window.statusBar()->currentMessage().contains("地址已变化"));
    QVERIFY(!receivedClipboard.load());
    duringRead = {};
    devices->found(peer);
    clipboard = QString(QChar(0xd800)); // isolated high surrogate
    (*action)->trigger();
    QVERIFY(window.statusBar()->currentMessage().contains("Unicode"));
    QVERIFY(!receivedClipboard.load());
    clipboard = QString("从界面发送");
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
