#include "core/Protocol.h"
#include "Serialize/Serialize.h"

#include <chrono>
#include <stdexcept>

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
} // namespace

Bytes encode(const DeviceInfo& value)
{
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
    if (!finished(r) || value.device_id.empty() || value.device_id.size() > 64 ||
        value.name.empty() || value.name.size() > 255 || value.ip.size() > 64 || !value.tcp_port)
        return false;
    value.last_seen_ms = nowMs();
    out = std::move(value);
    return true;
}

Bytes encode(const Offer& value)
{
    BinaryWriter w;
    w.writeString(value.transfer_id);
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
    BinaryWriter w;
    w.writeString(value.transfer_id);
    w.writeString(value.rel_path);
    w.writeU64(value.offset);
    w.writeU32(value.raw_size);
    w.writeU8((value.compressed ? 1 : 0) | (value.encrypted ? 2 : 0) | (value.gzip ? 4 : 0));
    if (value.payload.empty()) w.writeVarint(0);
    else w.writeBytes(value.payload);
    return w.data();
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
    BinaryWriter w;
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
    BinaryWriter w;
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
    if (!validType(type) || payload.size() > maxFrameSize)
        throw std::runtime_error("无效的帧类型或长度");
    BinaryWriter w(frameHeaderSize + payload.size());
    w.writeU8(static_cast<std::uint8_t>(type));
    w.writeU32(static_cast<std::uint32_t>(payload.size()));
    auto result = w.data();
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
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
