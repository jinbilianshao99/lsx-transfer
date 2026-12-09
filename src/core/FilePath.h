#pragma once

#include <filesystem>

namespace lsx::transfer {

inline std::filesystem::path ioPath(const std::filesystem::path& path)
{
#ifdef _WIN32
    // 绝对扩展路径允许 Win32 文件 API 处理超过 MAX_PATH 的传输目录。
    if (path.native().rfind(LR"(\\?\)", 0) == 0) return path;
    auto normalized = std::filesystem::absolute(path).lexically_normal();
    normalized.make_preferred();
    const auto& value = normalized.native();
    if (value.rfind(LR"(\\)", 0) == 0) return LR"(\\?\UNC\)" + value.substr(2);
    return LR"(\\?\)" + value;
#else
    return path;
#endif
}

} // namespace lsx::transfer
