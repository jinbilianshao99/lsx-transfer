#include "core/Crypto.h"
#include "core/Settings.h"
#include "core/Transfer.h"
#include "gui/MainWindow.h"
#include "gui/DeviceListWidget.h"
#include "gui/TransferPanel.h"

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
    void queueRetentionAndContentTypes();
    void legacyTransport();
    void settingsAndListenerRecovery();
    void hruftPeerOnDiscoveryPort();
    void dragFileAndAcceptClipboard();
};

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
    desktop.readClipboard = [&](QWidget&) { return clipboard; };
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
    QDropEvent drop(QPointF(10, 10), both, &mime, Qt::LeftButton, Qt::ShiftModifier);
    window.dropEvent(&drop);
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
