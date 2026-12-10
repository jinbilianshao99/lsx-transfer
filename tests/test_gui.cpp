#include "core/Crypto.h"
#include "core/Settings.h"
#include "core/Transfer.h"
#include "gui/MainWindow.h"
#include "gui/SystemClipboard.h"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDragEnterEvent>
#include <QFile>
#include <QLineEdit>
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

class GuiTest : public QObject {
    Q_OBJECT
private slots:
    void dragFileAndAcceptClipboard();
};

void GuiTest::dragFileAndAcceptClipboard()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const auto root = fs::u8path(temporary.path().toStdString());
    const auto config = root / "settings.ini";
    qputenv("LSX_TRANSFER_CONFIG", QByteArray::fromStdString(config.u8string()));
    const auto key = randomBytes(32);
    const TransferOptions options{key, true, chunkSize, 3};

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
    Discovery discovery;
    discovery.start(peer, [](const DeviceInfo&) {});
    MainWindow window;
    window.show();

    auto* devices = window.findChild<QListWidget*>("deviceList");
    QVERIFY(devices);
    QTRY_VERIFY_WITH_TIMEOUT(!devices->findItems("配对设备", Qt::MatchStartsWith).isEmpty(), 5000);
    const auto matches = devices->findItems("配对设备", Qt::MatchStartsWith);
    QCOMPARE(matches.size(), 1);
    devices->setCurrentItem(matches.front());

    QFile file(temporary.filePath("资料 2026.txt"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("drag and drop"), 13);
    file.close();
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(file.fileName())});
    QDragEnterEvent drag(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &drag);
    QVERIFY(drag.isAccepted());
    QDropEvent drop(QPointF(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&window, &drop);
    QVERIFY(drop.isAccepted());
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

    QVERIFY(writeSystemClipboard(window, QString("从界面发送")));
    const auto actions = window.findChildren<QAction*>();
    const auto action = std::find_if(actions.begin(), actions.end(), [](QAction* value) {
        return value->text() == "发送剪贴板";
    });
    QVERIFY(action != actions.end());
    (*action)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(receivedClipboard.load(), 5000);

    auto reply = std::async(std::launch::async, [&] {
        return manager.sendClipboard(settings.device, "来自对端的剪贴板");
    });
    QMessageBox* prompt = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((prompt = window.findChild<QMessageBox*>("incomingRequest")), 5000);
    QTest::mouseClick(prompt->button(QMessageBox::Yes), Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(readSystemClipboard(window) == QString("来自对端的剪贴板"), 5000);
    QTRY_VERIFY_WITH_TIMEOUT(reply.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 5000);
    QVERIFY(reply.get().status == "ok");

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
    QVERIFY(writeSystemClipboard(window, QString("从界面发送")));
    (*action)->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(receivedClipboard.load(), 5000);
}

QTEST_MAIN(GuiTest)
#include "test_gui.moc"
