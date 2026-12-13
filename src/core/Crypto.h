#pragma once
#include "core/Protocol.h"

#include <filesystem>
#include <functional>

namespace lsx::transfer {

Bytes randomBytes(std::size_t size);
std::string randomId();
std::string keyToBase64(const Bytes& key);
Bytes keyFromBase64(const std::string& key);
Bytes authenticate(const Bytes& key, const Bytes& message);
bool verifyMac(const Bytes& expected, const std::uint8_t* observed);
std::string sha256Text(const Bytes& value);
std::string sha256File(const std::filesystem::path& path,
                       const std::function<void()>& onBlock = {});
// Success replaces only payload/size/flags. On exception the entire chunk is unchanged.
void packChunk(Chunk& chunk, const Bytes& source, const Bytes& key, bool encrypt, bool gzip = false);
Bytes unpackChunk(const Chunk& chunk, const Bytes& key, bool requireEncryption);

} // namespace lsx::transfer
