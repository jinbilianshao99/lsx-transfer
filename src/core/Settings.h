#pragma once
#include "core/Transfer.h"

namespace lsx::transfer {

struct Settings {
    DeviceInfo device;
    TransferOptions transfer;
    bool auto_accept = false;
    std::filesystem::path destination, history_path;

    static std::filesystem::path dataDirectory();
    static std::filesystem::path configPath();
    static Settings load(const std::filesystem::path& path);
    void save(const std::filesystem::path& path) const;
};

} // namespace lsx::transfer
