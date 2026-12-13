#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lsx::transfer {

using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t frameHeaderSize = 5;
constexpr std::size_t maxFrameSize = 4 * 1024 * 1024;
constexpr std::size_t frameTagSize = 32; // HMAC-SHA256, included in the transmitted length
constexpr std::size_t chunkSize = 256 * 1024;
constexpr std::size_t maxFiles = 10000;

enum class MsgType : std::uint8_t {
    Announce = 0x01, AnnounceAck = 0x02, Offer = 0x10, OfferAck = 0x11,
    DataChunk = 0x20, ChunkAck = 0x21, Complete = 0x30, Clipboard = 0x40,
    Hello = 0x50, Challenge = 0x51, Verifying = 0x52, Error = 0x7f
};

struct DeviceInfo {
    std::string device_id, name, ip;
    std::uint16_t tcp_port = 0;
    std::int64_t last_seen_ms = 0;
};

struct FileEntry {
    std::string rel_path;
    std::uint64_t size = 0;
    std::string sha256;
};

struct Offer {
    std::string transfer_id;
    std::vector<FileEntry> files;
    std::uint64_t total_bytes = 0;
};

struct Chunk {
    std::string transfer_id, rel_path;
    std::uint64_t offset = 0;
    std::uint32_t raw_size = 0;
    Bytes payload;
    bool compressed = false, encrypted = false, gzip = false;
};

struct OfferAck { std::vector<std::uint64_t> offsets; };
struct ChunkAck { std::uint64_t next = 0; };
struct Frame { MsgType type; Bytes payload; };

// Port 0 is allowed before binding, but never for an announced identity.
void checkWireIdentity(const DeviceInfo&);
// Preflight using UTF-8 names and fixed-width SHA-256 text, before reading file contents.
void checkOfferBudget(const std::vector<FileEntry>& files);
// Error frames are authenticated but not encrypted. Never send local diagnostics.
Bytes peerErrorPayload(const std::string& localMessage);
// Inbound error text reaches the terminal and the history database; drop control bytes.
std::string peerErrorText(const Bytes& payload);

Bytes encode(const DeviceInfo&);
Bytes encode(const Offer&);
// v1 uses the sender ID in place of the transfer ID for the manifest digest.
Bytes encodeOfferWithId(const Offer&, const std::string& id);
Bytes encode(const Chunk&);
Bytes encode(const OfferAck&);
Bytes encode(const ChunkAck&);
bool decode(const Bytes&, DeviceInfo&);
bool decode(const Bytes&, Offer&);
bool decode(const Bytes&, Chunk&);
bool decode(const Bytes&, OfferAck&);
bool decode(const Bytes&, ChunkAck&);
Bytes encodeFrame(MsgType, const Bytes&);
// Append an existing v1 tag directly to the wire buffer. The wire length includes the tag.
Bytes encodeTaggedFrame(MsgType, const Bytes& payload, const Bytes& tag);
// v1 authenticates the untagged frame followed by the little-endian sequence number.
Bytes frameMacInput(MsgType, const Bytes&, std::uint64_t sequence);
bool decodeHeader(const Bytes&, MsgType&, std::uint32_t&);
bool decodeFrame(const Bytes&, Frame&);
std::int64_t nowMs();

} // namespace lsx::transfer
