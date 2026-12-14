#include "core/Crypto.h"
#include "core/FilePath.h"
#include "Compress/Compress.h"
#include "Crypto/Aes.h"
#include "Crypto/Hash.h"
// Use the same bit-buffer layout as miniz_tinfl.c, including on 64-bit builds.
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "third_party/miniz/miniz.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

#include <array>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace lsx::transfer {
namespace crypto = LSX_LIB::Crypto;
namespace compress = LSX_LIB::Compress;
namespace {

constexpr std::size_t ivSize = 16;
constexpr std::size_t macSize = 32;

class FileDigest {
public:
#ifdef _WIN32
    FileDigest()
    {
        if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
            throw std::runtime_error("SHA256 初始化失败");
        if (BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
            BCryptCloseAlgorithmProvider(algorithm_, 0);
            throw std::runtime_error("SHA256 初始化失败");
        }
    }

    ~FileDigest()
    {
        BCryptDestroyHash(hash_);
        BCryptCloseAlgorithmProvider(algorithm_, 0);
    }

    void update(std::uint8_t* data, std::size_t count)
    {
        if (BCryptHashData(hash_, data, static_cast<ULONG>(count), 0) < 0)
            throw std::runtime_error("SHA256 更新失败");
    }

    void finish(std::array<std::uint8_t, 32>& result)
    {
        if (BCryptFinishHash(hash_, result.data(), result.size(), 0) < 0)
            throw std::runtime_error("SHA256 计算失败");
    }

private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
#else
    FileDigest()
    {
        if (!context_ || EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) != 1)
            throw std::runtime_error("SHA256 初始化失败");
    }

    void update(std::uint8_t* data, std::size_t count)
    {
        if (EVP_DigestUpdate(context_.get(), data, count) != 1)
            throw std::runtime_error("SHA256 更新失败");
    }

    void finish(std::array<std::uint8_t, 32>& result)
    {
        unsigned int length = 0;
        if (EVP_DigestFinal_ex(context_.get(), result.data(), &length) != 1 || length != result.size())
            throw std::runtime_error("SHA256 计算失败");
    }

private:
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_{EVP_MD_CTX_new(), EVP_MD_CTX_free};
#endif
};

Bytes derive(const Bytes& key, const std::string& label)
{
    return authenticate(key, Bytes(label.begin(), label.end()));
}
} // namespace

Bytes randomBytes(std::size_t size)
{
    Bytes result(size);
    if (size == 0) return result;
#ifdef _WIN32
    const bool ok = BCryptGenRandom(nullptr, result.data(), static_cast<ULONG>(size),
                                   BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
#else
    const bool ok = RAND_bytes(result.data(), static_cast<int>(size)) == 1;
#endif
    if (!ok) throw std::runtime_error("系统随机数生成失败");
    return result;
}

std::string randomId() { return crypto::hexEncode(randomBytes(16)); }

std::string keyToBase64(const Bytes& key)
{
    return crypto::base64Encode(key.data(), key.size());
}

Bytes keyFromBase64(const std::string& key)
{
    auto result = crypto::base64Decode(key);
    if (result.size() != 32 || keyToBase64(result) != key)
        throw std::runtime_error("共享密钥必须为 32 字节的标准 Base64");
    return result;
}

Bytes authenticate(const Bytes& key, const Bytes& message)
{
    const auto mac = crypto::hmacSha256(key.data(), key.size(), message.data(), message.size());
    return Bytes(mac.begin(), mac.end());
}

bool verifyMac(const Bytes& expected, const std::uint8_t* observed)
{
    return expected.size() == macSize && crypto::constantTimeEquals(
        expected.data(), macSize, observed, macSize);
}

std::string sha256Text(const Bytes& value)
{
    return crypto::sha256Hex(value.data(), value.size());
}

std::string sha256File(const std::filesystem::path& path, const std::function<void()>& onBlock)
{
    std::ifstream file(ioPath(path), std::ios::binary);
    if (!file) throw std::runtime_error("无法读取文件：" + path.u8string());
    FileDigest digest;
    Bytes buffer(chunkSize);
    while (file.read(reinterpret_cast<char*>(buffer.data()), buffer.size()) || file.gcount()) {
        if (onBlock) onBlock();
        digest.update(buffer.data(), static_cast<std::size_t>(file.gcount()));
    }
    if (file.bad() || !file.eof()) throw std::runtime_error("文件读取失败：" + path.u8string());
    std::array<std::uint8_t, 32> result{};
    digest.finish(result);
    return crypto::hexEncode(result.data(), result.size());
}

void packChunk(Chunk& chunk, const Bytes& source, const Bytes& key, bool encrypt, bool gzip)
{
    if (source.empty() || source.size() > chunkSize)
        throw std::runtime_error("数据块大小无效");
    if (encrypt && key.size() != 32) throw std::runtime_error("加密密钥无效");

    // Keep the old chunk intact until every operation has succeeded. The source
    // can even alias chunk.payload when a caller repacks an existing block.
    const auto rawSize = static_cast<std::uint32_t>(source.size());
    Bytes payload;
    if (source.size() >= 1024) {
        auto candidate = gzip ? compress::gzipCompress(source, compress::Level::Default) :
                                compress::deflate(source.data(), source.size(), compress::Level::Default);
        if (!candidate.empty() && candidate.size() < source.size()) payload = std::move(candidate);
    }
    const bool compressed = !payload.empty();
    if (encrypt) {
        const auto iv = randomBytes(ivSize);
        const crypto::Aes aes(derive(key, "lsx-transfer chunk aes v1"));
        if (!aes.valid()) throw std::runtime_error("AES 初始化失败");
        const auto encrypted = aes.cbcEncrypt(compressed ? payload : source, iv);
        if (encrypted.empty()) throw std::runtime_error("AES 加密失败");

        // Authenticate IV || ciphertext; v1 transmits IV || tag || ciphertext.
        payload.clear();
        payload.reserve(ivSize + macSize + encrypted.size());
        payload.insert(payload.end(), iv.begin(), iv.end());
        payload.insert(payload.end(), encrypted.begin(), encrypted.end());
        const auto mac = authenticate(derive(key, "lsx-transfer chunk mac v1"), payload);
        payload.insert(payload.begin() + ivSize, mac.begin(), mac.end());
    } else if (!compressed) {
        payload = source;
    }

    chunk.payload.swap(payload);
    chunk.raw_size = rawSize;
    chunk.compressed = compressed;
    chunk.gzip = compressed && gzip;
    chunk.encrypted = encrypt;
}

Bytes unpackChunk(const Chunk& chunk, const Bytes& key, bool requireEncryption)
{
    const auto& payload = chunk.payload;
    if (chunk.raw_size == 0 || chunk.raw_size > chunkSize || payload.empty() ||
        payload.size() > chunkSize + 64) throw std::runtime_error("数据块大小无效");
    if (requireEncryption && !chunk.encrypted) throw std::runtime_error("对端未启用加密");
    Bytes result;
    if (chunk.encrypted) {
        if (key.size() != 32 || payload.size() < ivSize + macSize + 16 ||
            (payload.size() - ivSize - macSize) % 16 != 0)
            throw std::runtime_error("密文长度或密钥无效");
        const Bytes iv(payload.begin(), payload.begin() + ivSize);
        Bytes input;
        input.reserve(payload.size() - macSize);
        input.insert(input.end(), iv.begin(), iv.end());
        input.insert(input.end(), payload.begin() + ivSize + macSize, payload.end());
        const auto expected = authenticate(derive(key, "lsx-transfer chunk mac v1"), input);
        if (!verifyMac(expected, payload.data() + ivSize))
            throw std::runtime_error("数据块 MAC 校验失败");
        input.erase(input.begin(), input.begin() + ivSize);
        const crypto::Aes aes(derive(key, "lsx-transfer chunk aes v1"));
        result = aes.cbcDecrypt(input, iv);
        if (result.empty()) throw std::runtime_error("AES 解密失败");
    }
    if (chunk.compressed) {
        // 直接用 liblsx 内置 miniz 的定长接口，避免 inflate 在声明长度不足时继续扩容。
        Bytes expanded(chunk.raw_size);
        const auto& encoded = chunk.encrypted ? result : payload;
        const auto* input = encoded.data();
        auto size = encoded.size();
        std::uint32_t checksum = 0;
        if (chunk.gzip) {
            constexpr std::size_t gzipHeader = 10, gzipTrailer = 8;
            if (size <= gzipHeader + gzipTrailer || input[0] != 0x1f || input[1] != 0x8b ||
                input[2] != 8 || input[3] != 0)
                throw std::runtime_error("gzip 数据头无效");
            const auto* trailer = input + size - gzipTrailer;
            const auto readU32 = [](const std::uint8_t* p) {
                std::uint32_t value = 0;
                for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t(p[i]) << (8 * i);
                return value;
            };
            checksum = readU32(trailer);
            if (readU32(trailer + 4) != chunk.raw_size)
                throw std::runtime_error("gzip 声明长度不匹配");
            input += gzipHeader;
            size -= gzipHeader + gzipTrailer;
        }
        // v1 每块只有一条压缩流。高层接口只返回输出长度，无法发现多余成员。
        tinfl_decompressor decoder;
        tinfl_init(&decoder);
        auto consumed = size;
        auto produced = expanded.size();
        const auto status = tinfl_decompress(&decoder, input, &consumed, expanded.data(),
                                             expanded.data(), &produced,
                                             TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        if (status != TINFL_STATUS_DONE || consumed != size || produced != expanded.size() ||
            (chunk.gzip && compress::crc32(expanded.data(), expanded.size()) != checksum))
            throw std::runtime_error("解压后的长度或校验和无效");
        return expanded;
    }
    if (!chunk.encrypted) {
        if (payload.size() != chunk.raw_size) throw std::runtime_error("数据块长度不匹配");
        return payload;
    }
    if (result.size() != chunk.raw_size) throw std::runtime_error("数据块长度不匹配");
    return result;
}

} // namespace lsx::transfer
