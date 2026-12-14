#pragma once

#include "core/Discovery.h"
#include "gui/SystemClipboard.h"
#include "core/History.h"
#include "core/Settings.h"

#include <QMainWindow>
#include <QStringList>
#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <mutex>
#include <thread>

class DeviceListWidget;
class HistoryView;
class TransferPanel;
class QAction;
class QSystemTrayIcon;
class QFrame;
class QLabel;
class QPushButton;

// Tests can use an isolated profile, synthetic peer list and in-memory clipboard.
struct DesktopServices {
    std::filesystem::path configPath;
    bool discover = true, loopbackOnly = false;
    std::function<std::optional<QString>(QWidget&)> readClipboard = lsx::transfer::readSystemClipboard;
    std::function<bool(QWidget&, const QString&)> writeClipboard = lsx::transfer::writeSystemClipboard;
    std::function<QStringList(QWidget*)> chooseFiles;
    std::chrono::milliseconds confirmationTimeout{60000};
};

class MainWindow : public QMainWindow {
public:
    explicit MainWindow(QWidget* parent = nullptr, DesktopServices desktop = {});
    ~MainWindow() override;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    struct Outgoing {
        std::shared_ptr<std::atomic<bool>> done;
        std::thread thread;
    };

    void startServices(bool persist = false);
    void startDiscovery();
    void refreshServices();
    void requireIdle();
    void stopServices();
    void editSettings();
    void addDirectPeer();
    void verifyPeerIdentity();
    void showLocalAddresses();
    void setDragActive(bool active);
    void chooseFiles();
    bool sendFiles(const QStringList& paths, const lsx::transfer::DeviceInfo& target);
    void sendClipboard();
    void testConnection();
    void showFailure(const QString& report, const lsx::transfer::Diagnostic& result);
    void showTransferDiagnosis(const QString& report);
    bool enqueue(std::function<void(const lsx::transfer::TransferManager&)> work);
    void reapOutgoing();
    bool sameTarget(const lsx::transfer::DeviceInfo& target,
                    const std::shared_ptr<std::atomic<bool>>& token);
    void updateActions();
    void refreshActivity();
    void alert(const QString& message);
    bool acceptRequest(const lsx::transfer::ReceiveRequest& request);
    void showIncoming(const lsx::transfer::ReceiveRequest& request,
                      const std::shared_ptr<std::promise<bool>>& answer,
                      std::chrono::steady_clock::time_point deadline);

    DesktopServices desktop_;
    std::filesystem::path configPath_;
    lsx::transfer::Settings settings_;
    std::shared_ptr<lsx::transfer::History> history_;
    std::unique_ptr<lsx::transfer::TransferManager> manager_;
    lsx::transfer::Discovery discovery_;
    std::atomic<bool> stopping_{true};
    std::mutex acceptGate_, progressMutex_;
    struct Progress { lsx::transfer::TransferRecord record; std::uint64_t bytes; };
    std::map<std::string, Progress> pendingProgress_;
    bool historyDirty_ = true;
    std::shared_ptr<lsx::transfer::History> querySource_;
    std::future<std::vector<lsx::transfer::TransferRecord>> historyQuery_;
    std::vector<Outgoing> outgoing_;
    DeviceListWidget* devices_ = nullptr;
    TransferPanel* transfers_ = nullptr;
    HistoryView* historyView_ = nullptr;
    QSystemTrayIcon* tray_ = nullptr;
    QLabel* hostCaption_ = nullptr;
    QLabel* deviceCount_ = nullptr;
    QLabel* emptyDevices_ = nullptr;
    QPushButton* verifyPeer_ = nullptr;
    QPushButton* removeDirect_ = nullptr;
    QLabel* peerTitle_ = nullptr;
    QLabel* peerAddress_ = nullptr;
    QLabel* modeLabel_ = nullptr;
    QLabel* emptyQueue_ = nullptr;
    QLabel* connectionStatus_ = nullptr;
    QFrame* peerCard_ = nullptr;
    QAction* filesAction_ = nullptr;
    QAction* clipboardAction_ = nullptr;
    QAction* checkAction_ = nullptr;
    std::shared_ptr<std::atomic<bool>> cancelCheck_;
    std::future<lsx::transfer::Diagnostic> checkResult_;
    QLabel* failureSummary_ = nullptr;
    QPushButton* failureDetails_ = nullptr;
    QString lastFailure_;
    std::shared_ptr<std::atomic<bool>> serviceToken_;
};
