#pragma once
#include "core/Protocol.h"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>

namespace lsx::transfer {

enum class FileTransport { Tcp, Hruft };
bool hruftAvailable();

struct TransferOptions {
    Bytes key;
    bool encrypt = true;
    std::size_t block_size = chunkSize;
    unsigned max_parallel = 3;
    bool gzip = false;
    FileTransport transport = FileTransport::Tcp;
};

struct TransferRecord {
    std::string id, direction, peer_name, peer_ip, status, error;
    std::size_t file_count = 0;
    std::uint64_t total_bytes = 0;
    std::int64_t started_at = 0, finished_at = 0;
    std::string display_name;
};

struct ReceiveRequest {
    DeviceInfo peer;
    Offer offer;
    bool clipboard = false;
};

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
    void listen(const std::filesystem::path& destination);
    void stop();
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
