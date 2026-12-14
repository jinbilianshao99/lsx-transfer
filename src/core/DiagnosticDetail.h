#pragma once

#include "core/Transfer.h"

#include <chrono>
#include <stdexcept>

namespace lsx::transfer::detail {

constexpr std::size_t nonceSize = 32;
constexpr auto handshakeTimeout = std::chrono::seconds(5);

class PeerRejected : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// These types are local only: never infer a local storage diagnosis from
// peer-controlled strings, callbacks or old database entries.
struct ReceiveFileError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct PublishedConflict : std::runtime_error {
    PublishedConflict() : std::runtime_error("已接收批次的文件内容不同、缺失或路径已改变") {}
};

// Set immediately before each operation. Hints are chosen from the actual
// stage, exception type and a short allowlist; never copy exception text.
struct FailureContext {
    const char* stage = "prepare";
    bool hruft = false;
    Diagnostic describe(const TransferRecord& record, const std::exception& error) const;
};

} // namespace lsx::transfer::detail
