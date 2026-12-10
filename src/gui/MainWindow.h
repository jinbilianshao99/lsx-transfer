#pragma once

#include "core/Discovery.h"
#include "core/History.h"
#include "core/Settings.h"

#include <QMainWindow>
#include <future>

class DeviceListWidget;
class HistoryView;
class TransferPanel;
class QAction;
class QSystemTrayIcon;
class QFrame;
class QLabel;

class MainWindow : public QMainWindow {
public:
    explicit MainWindow(QWidget* parent = nullptr);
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

    void startServices();
    void stopServices();
    void editSettings();
    void addDirectPeer();
    void showLocalAddresses();
    void setDragActive(bool active);
    void chooseFiles();
    void sendFiles(const QStringList& paths);
    void sendClipboard();
    void enqueue(std::function<void(const lsx::transfer::TransferManager&)> work);
    void updateActions();
    void updateHistory();
    void alert(const QString& message);
    bool acceptRequest(const lsx::transfer::ReceiveRequest& request);
    void showIncoming(const lsx::transfer::ReceiveRequest& request,
                      const std::shared_ptr<std::promise<bool>>& answer);

    std::filesystem::path configPath_;
    lsx::transfer::Settings settings_;
    std::shared_ptr<lsx::transfer::History> history_;
    std::unique_ptr<lsx::transfer::TransferManager> manager_;
    lsx::transfer::Discovery discovery_;
    std::atomic<bool> stopping_{false};
    std::vector<Outgoing> outgoing_;
    DeviceListWidget* devices_ = nullptr;
    TransferPanel* transfers_ = nullptr;
    HistoryView* historyView_ = nullptr;
    QSystemTrayIcon* tray_ = nullptr;
    QLabel* hostCaption_ = nullptr;
    QLabel* deviceCount_ = nullptr;
    QLabel* emptyDevices_ = nullptr;
    QLabel* peerTitle_ = nullptr;
    QLabel* peerAddress_ = nullptr;
    QLabel* modeLabel_ = nullptr;
    QLabel* emptyQueue_ = nullptr;
    QLabel* connectionStatus_ = nullptr;
    QFrame* peerCard_ = nullptr;
    QAction* filesAction_ = nullptr;
    QAction* clipboardAction_ = nullptr;
    std::shared_ptr<std::atomic<bool>> serviceToken_;
};
