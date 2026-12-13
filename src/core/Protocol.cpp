#include "core/Protocol.h"
#include "Serialize/Serialize.h"

#include <chrono>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace lsx::transfer {
using LSX_LIB::Serialize::BinaryReader;
using LSX_LIB::Serialize::BinaryWriter;

namespace {
bool finished(const BinaryReader& reader)
{
    return !reader.fail() && reader.remaining() == 0;
}

bool validType(MsgType type)
{
    switch (type) {
    case MsgType::Announce: case MsgType::AnnounceAck: case MsgType::Offer:
    case MsgType::OfferAck: case MsgType::DataChunk: case MsgType::ChunkAck:
    case MsgType::Complete: case MsgType::Clipboard: case MsgType::Hello:
    case MsgType::Challenge: case MsgType::Verifying: case MsgType::Error:
        return true;
    }
    return false;
}

bool validIdentity(const DeviceInfo& device)
{
    return !device.device_id.empty() && device.device_id.size() <= 64 &&
           !device.name.empty() && device.name.size() <= 255 && device.ip.size() <= 64 &&
           device.tcp_port != 0;
}

// Size of the unsigned LEB128 prefix produced by BinaryWriter::writeVarint.
constexpr std::size_t varintSize(std::size_t value)
{
    std::size_t size = 1;
    while (value >= 128) {
        ++size;
        value >>= 7;
    }
    return size;
}

Bytes frameBytes(MsgType type, const Bytes& payload, std::size_t extraCapacity,
                 const Bytes* tag = nullptr)
{
    const auto tagBytes = tag ? frameTagSize : 0;
    if (!validType(type) || payload.size() > maxFrameSize - tagBytes ||
        (tag && tag->size() != frameTagSize))
        throw std::runtime_error("无效的帧类型或长度");
    Bytes result;
    const auto length = static_cast<std::uint32_t>(payload.size() + tagBytes);
    result.reserve(frameHeaderSize + length + extraCapacity);
    result.push_back(static_cast<std::uint8_t>(type));
    for (unsigned i = 0; i < 4; ++i)
        result.push_back(static_cast<std::uint8_t>(length >> (8 * i)));
    result.insert(result.end(), payload.begin(), payload.end());
    if (tag) result.insert(result.end(), tag->begin(), tag->end());
    return result;
}
} // namespace

void checkWireIdentity(const DeviceInfo& device)
{
    if (!validIdentity(device))
        throw std::runtime_error("本机设备信息无效，请检查设备标识、名称和监听端口");
}

void checkOfferBudget(const std::vector<FileEntry>& files)
{
    if (files.empty() || files.size() > maxFiles)
        throw std::runtime_error("文件清单数量无效");
    constexpr std::size_t digestBytes = 64; // SHA-256 hex, for both transfer ID and file hashes.
    constexpr auto digestField = varintSize(digestBytes) + digestBytes;
    std::size_t used = digestField + varintSize(files.size()) + sizeof(std::uint64_t);
    for (const auto& entry : files) {
        const auto bytes = entry.rel_path.size();
        if (bytes > 4096) throw std::runtime_error("清单中的文件名过长");
        used += varintSize(bytes) + bytes + sizeof(std::uint64_t) + digestField;
        if (used > maxFrameSize - frameTagSize)
            throw std::runtime_error("文件清单超过单帧上限，请分批发送或缩短文件名");
    }
}

std::string peerErrorText(const Bytes& payload)
{
    std::string text;
    text.reserve(payload.size());
    for (const auto byte : payload) {
        if (byte == '\t' || (byte >= 0x20 && byte != 0x7f)) text.push_back(static_cast<char>(byte));
    }
    return text;
}

Bytes peerErrorPayload(const std::string& localMessage)
{
    // Fixed, public text only. Unknown errors never inherit any part of the input.
    std::string_view message = "E_RECEIVE 接收失败，请在接收端查看详情";
    if (localMessage == "接收方拒绝文件" || localMessage == "接收方拒绝剪贴板")
        message = "E_DECLINED 接收方拒绝请求";
    else if (localMessage == "对端未启用加密")
        message = "E_ENCRYPTION 接收方要求加密，请在两端启用加密";
    else if (localMessage == "传输已取消")
        message = "E_CANCELLED 接收方已取消传输";
    return Bytes(message.begin(), message.end());
}

Bytes encode(const DeviceInfo& value)
{
    checkWireIdentity(value);
    BinaryWriter w;
    w.writeString(value.device_id);
    w.writeString(value.name);
    w.writeString(value.ip);
    w.writeU16(value.tcp_port);
    return w.data();
}

bool decode(const Bytes& input, DeviceInfo& out)
{
    BinaryReader r(input);
    DeviceInfo value;
    value.device_id = r.readString();
    value.name = r.readString();
    value.ip = r.readString();
    value.tcp_port = r.readU16();
    if (!finished(r) || !validIdentity(value)) return false;
    value.last_seen_ms = nowMs();
    out = std::move(value);
    return true;
}

Bytes encode(const Offer& value)
{
    return encodeOfferWithId(value, value.transfer_id);
}

Bytes encodeOfferWithId(const Offer& value, const std::string& id)
{
    const auto fieldSize = [](std::size_t n) { return varintSize(n) + n; };
    auto size = fieldSize(id.size()) + varintSize(value.files.size()) + sizeof(value.total_bytes);
    for (const auto& file : value.files)
        size += fieldSize(file.rel_path.size()) + sizeof(file.size) + fieldSize(file.sha256.size());
    BinaryWriter w(size);
    w.writeString(id);
    w.writeVarint(value.files.size());
    for (const auto& file : value.files) {
        w.writeString(file.rel_path);
        w.writeU64(file.size);
        w.writeString(file.sha256);
    }
    w.writeU64(value.total_bytes);
    return w.data();
}

bool decode(const Bytes& input, Offer& out)
{
    BinaryReader r(input);
    Offer value;
    value.transfer_id = r.readString();
    const auto count = r.readVarint();
    if (r.fail() || count > maxFiles || count > r.remaining() / 10) return false;
    value.files.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) {
        FileEntry file;
        file.rel_path = r.readString();
        file.size = r.readU64();
        file.sha256 = r.readString();
        if (r.fail() || file.rel_path.size() > 4096 || file.sha256.size() > 64) return false;
        value.files.push_back(std::move(file));
    }
    value.total_bytes = r.readU64();
    if (!finished(r) || value.transfer_id.empty() || value.transfer_id.size() > 64) return false;
    out = std::move(value);
    return true;
}

Bytes encode(const Chunk& value)
{
    const auto fieldSize = [](std::size_t n) { return varintSize(n) + n; };
    BinaryWriter w(fieldSize(value.transfer_id.size()) + fieldSize(value.rel_path.size()) +
                   sizeof(value.offset) + sizeof(value.raw_size) + 1 + varintSize(value.payload.size()));
    w.writeString(value.transfer_id);
    w.writeString(value.rel_path);
    w.writeU64(value.offset);
    w.writeU32(value.raw_size);
    w.writeU8((value.compressed ? 1 : 0) | (value.encrypted ? 2 : 0) | (value.gzip ? 4 : 0));
    // liblsx 0.8 returns its writer buffer by const reference. Only stage the header
    // there; copy the (potentially 256 KiB) payload once into the final vector.
    w.writeVarint(value.payload.size());
    const auto& header = w.data();
    Bytes result;
    result.reserve(header.size() + value.payload.size());
    result.insert(result.end(), header.begin(), header.end());
    result.insert(result.end(), value.payload.begin(), value.payload.end());
    return result;
}

bool decode(const Bytes& input, Chunk& out)
{
    BinaryReader r(input);
    Chunk value;
    value.transfer_id = r.readString();
    value.rel_path = r.readString();
    value.offset = r.readU64();
    value.raw_size = r.readU32();
    const auto flags = r.readU8();
    value.payload = r.readBytes();
    if (!finished(r) || flags > 7 || ((flags & 4) && !(flags & 1)) || !value.raw_size || value.raw_size > chunkSize ||
        value.payload.size() > chunkSize + 64 || value.transfer_id.size() > 64 ||
        value.rel_path.size() > 4096) return false;
    value.compressed = (flags & 1) != 0;
    value.encrypted = (flags & 2) != 0;
    value.gzip = (flags & 4) != 0;
    out = std::move(value);
    return true;
}

Bytes encode(const OfferAck& value)
{
    BinaryWriter w(varintSize(value.offsets.size()) + value.offsets.size() * sizeof(std::uint64_t));
    w.writeVarint(value.offsets.size());
    for (auto offset : value.offsets) w.writeU64(offset);
    return w.data();
}

bool decode(const Bytes& input, OfferAck& out)
{
    BinaryReader r(input);
    const auto count = r.readVarint();
    if (r.fail() || count > maxFiles || count > r.remaining() / 8) return false;
    OfferAck ack;
    ack.offsets.reserve(static_cast<std::size_t>(count));
    for (std::uint64_t i = 0; i < count; ++i) ack.offsets.push_back(r.readU64());
    if (!finished(r)) return false;
    out = std::move(ack);
    return true;
}

Bytes encode(const ChunkAck& value)
{
    BinaryWriter w(sizeof(value.next));
    w.writeU64(value.next);
    return w.data();
}

bool decode(const Bytes& input, ChunkAck& out)
{
    BinaryReader r(input);
    const auto next = r.readU64();
    if (!finished(r)) return false;
    out.next = next;
    return true;
}

Bytes encodeFrame(MsgType type, const Bytes& payload)
{
    return frameBytes(type, payload, 0);
}

Bytes encodeTaggedFrame(MsgType type, const Bytes& payload, const Bytes& tag)
{
    return frameBytes(type, payload, 0, &tag);
}

Bytes frameMacInput(MsgType type, const Bytes& payload, std::uint64_t sequence)
{
    auto message = frameBytes(type, payload, sizeof(sequence));
    for (unsigned i = 0; i < sizeof(sequence); ++i)
        message.push_back(static_cast<std::uint8_t>(sequence >> (8 * i)));
    return message;
}

bool decodeHeader(const Bytes& input, MsgType& type, std::uint32_t& size)
{
    if (input.size() < frameHeaderSize) return false;
    BinaryReader r(input.data(), frameHeaderSize);
    type = static_cast<MsgType>(r.readU8());
    size = r.readU32();
    return finished(r) && validType(type) && size <= maxFrameSize;
}

bool decodeFrame(const Bytes& input, Frame& out)
{
    MsgType type;
    std::uint32_t size = 0;
    if (!decodeHeader(input, type, size) || input.size() != frameHeaderSize + size) return false;
    out = {type, Bytes(input.begin() + frameHeaderSize, input.end())};
    return true;
}

std::int64_t nowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

} // namespace lsx::transfer
