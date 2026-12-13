#pragma once
#include "core/Protocol.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>

namespace lsx::transfer {

enum class FileTransport { Tcp, Hruft };
bool hruftAvailable();

// 仅检查清单名称、同名冲突、数量和帧预算，不读取文件内容。
// 与 sendFiles 共用规则，失败时抛出 std::runtime_error；成功不代表文件可读。
void checkFileSelection(const std::vector<std::filesystem::path>& paths);

struct TransferOptions {
    Bytes key;
    bool encrypt = true;
    std::size_t block_size = chunkSize;
    unsigned max_parallel = 3;
    bool gzip = false;
    FileTransport transport = FileTransport::Tcp;
    // 每批发送后逐块核对 ACK；1 保留原有取消粒度，较大值可减少等待。
    unsigned tcp_window = 1; // 1..8
    bool loopback_only = false; // 禁止在本机回环以外的地址监听（含 HRUFT）
};

struct TransferRecord {
    std::string id, direction, peer_name, peer_ip, status, error;
    std::size_t file_count = 0;
    std::uint64_t total_bytes = 0;
    std::int64_t started_at = 0, finished_at = 0;
    std::string display_name;
    bool clipboard = false;
    std::string transfer_id; // 文件批次标识；同一发送设备、同一清单重试时不变。
    // 接收端 committed_unconfirmed：已应用，最终确认发送失败；
    // 发送端 unconfirmed：已发出提交请求，未收到明确结果。勿自动重放剪贴板。
};

struct ReceiveRequest {
    DeviceInfo peer;
    Offer offer;
    bool clipboard = false;
};

// 接收回调在各连接工作线程上同步运行，可能并发；发送回调在调用者线程运行。
// 回调中可以 requestStop()，不可析构本管理器或重新 listen()。
// clipboard 正常返回代表已交付；输出失败必须抛异常，否则将向发送方确认完成。
struct TransferCallbacks {
    std::function<bool(const ReceiveRequest&)> accept;
    std::function<void(const TransferRecord&, std::uint64_t)> progress;
    std::function<void(const TransferRecord&)> finished;
    std::function<void(const DeviceInfo&, const std::string&)> clipboard;
};

class TransferManager {
public:
    TransferManager(DeviceInfo identity, TransferOptions options, TransferCallbacks callbacks = {});
    ~TransferManager();
    // delayCreate 可用于配置预检：首次批准接收文件后才创建尚不存在的目录。
    void listen(const std::filesystem::path& destination, bool delayCreate = false);
    // 请求停止只影响接收。所有者调用 stop() 等待接收工作线程（含回调）退出；
    // 本管理器的接收回调内调用 stop() 等价于 requestStop()，不阻塞等待自己。
    // 发送任务由调用方取消、等待；所有发送均返回后再析构。
    void requestStop() noexcept;
    void stop();
    bool listening() const;
    std::string listenerError() const;
    std::uint16_t port() const;
    bool receiving() const;
    bool weakListening() const;
    TransferRecord sendFiles(const DeviceInfo& peer, const std::vector<std::filesystem::path>& paths,
                             const std::atomic<bool>* cancel = nullptr) const;
    TransferRecord sendClipboard(const DeviceInfo& peer, const std::string& text,
                                 const std::atomic<bool>* cancel = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lsx::transfer
