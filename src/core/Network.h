#pragma once

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <stdexcept>

namespace lsx::transfer {

inline void initializeNetworking()
{
#ifdef _WIN32
    static const struct Winsock {
        Winsock()
        {
            WSADATA data{};
            if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
                throw std::runtime_error("Winsock 初始化失败");
        }
        ~Winsock() { WSACleanup(); }
    } socketRuntime;
#endif
}

} // namespace lsx::transfer
