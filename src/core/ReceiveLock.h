#pragma once

#include "core/FilePath.h"

#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace lsx::transfer {

class ReceiveLock {
public:
    explicit ReceiveLock(const std::filesystem::path& path)
    {
#ifdef _WIN32
        handle_ = CreateFileW(ioPath(path).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                              nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            throw std::runtime_error("无法锁定接收批次，可能正在由另一进程接收");
#else
        fd_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) throw std::runtime_error("无法打开接收批次锁");
        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            ::close(fd_);
            throw std::runtime_error("无法锁定接收批次，可能正在由另一进程接收");
        }
#endif
    }

    ReceiveLock(const ReceiveLock&) = delete;
    ReceiveLock& operator=(const ReceiveLock&) = delete;

    ~ReceiveLock()
    {
#ifdef _WIN32
        CloseHandle(handle_);
#else
        ::close(fd_);
#endif
    }

private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};

} // namespace lsx::transfer
