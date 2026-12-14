#pragma once
#include "core/Transfer.h"
#include <stdexcept>

namespace lsx::transfer {

struct Settings {
    DeviceInfo device;
    TransferOptions transfer;
    bool auto_accept = false;
    std::filesystem::path destination, history_path;

    static std::filesystem::path dataDirectory();
    static std::filesystem::path configPath();
    struct InvalidStoredKey : std::runtime_error {
        InvalidStoredKey() : std::runtime_error("已保存的共享密钥格式无效，请用 --set-key 从标准输入重新导入") {}
    };
    static Settings load(const std::filesystem::path& path);
    // 只允许显式导入替换损坏的密钥。输入期间不持锁，写回前在锁内重读和核对。
    static void importKey(const std::filesystem::path& path, const std::function<Bytes()>& readKey);

    // 预检、展开路径、合并其他进程的修改，但不写回。服务启动后再 save；
    // 若预检后磁盘又变动，save 报错而不是让服务和磁盘使用两份配置。
    Settings prepare(const std::filesystem::path& path) const;
    // 使用 load 返回的快照编辑已有配置。设备 ID 被替换或同一字段冲突时
    // 不覆盖。无实际变更时仍检查最新状态，但不重写原 INI。
    void save(const std::filesystem::path& path);
    void save(const std::filesystem::path& path) const;

private:
    Settings reconcile(const std::filesystem::path& path, bool commit) const;
    std::shared_ptr<const Settings> baseline_;
    std::filesystem::path source_;
    bool prepared_ = false;
};

} // namespace lsx::transfer
