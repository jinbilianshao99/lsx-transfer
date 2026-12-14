#include "test_framework.h"
#include "core/Crypto.h"

using namespace lsx::transfer;

LSX_TEST(Crypto, RoundtripAndFreshIV)
{
    const auto key = randomBytes(32);
    LSX_EXPECT_EQ(keyFromBase64(keyToBase64(key)), key);
    const Bytes raw(chunkSize, 0x41);
    Chunk first, second;
    packChunk(first, raw, key, true);
    packChunk(second, raw, key, true);
    LSX_EXPECT_TRUE(first.encrypted && first.compressed);
    LSX_EXPECT_TRUE(first.payload != second.payload);
    LSX_EXPECT_EQ(unpackChunk(first, key, true), raw);
    packChunk(second, raw, key, true, true);
    LSX_EXPECT_TRUE(second.gzip && second.compressed);
    Chunk decoded;
    LSX_EXPECT_TRUE(decode(encode(second), decoded));
    LSX_EXPECT_EQ(unpackChunk(decoded, key, true), raw);
}

LSX_TEST(Crypto, TamperingRejected)
{
    const auto key = randomBytes(32);
    Chunk chunk;
    packChunk(chunk, {1, 2, 3}, key, true);
    chunk.payload[16] ^= 1;
    bool rejectedMac = false;
    try {
        unpackChunk(chunk, key, true);
    } catch (const std::exception& error) {
        rejectedMac = std::string(error.what()).find("MAC") != std::string::npos;
    }
    LSX_EXPECT_TRUE(rejectedMac);
}

LSX_TEST(Crypto, KnownAnswers)
{
    LSX_EXPECT_EQ(sha256Text({'a', 'b', 'c'}),
                  "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const Bytes expected{0xb0, 0x34, 0x4c, 0x61, 0xd8, 0xdb, 0x38, 0x53,
                         0x5c, 0xa8, 0xaf, 0xce, 0xaf, 0x0b, 0xf1, 0x2b,
                         0x88, 0x1d, 0xc2, 0x00, 0xc9, 0x83, 0x3d, 0xa7,
                         0x26, 0xe9, 0x37, 0x6c, 0x2e, 0x32, 0xcf, 0xf7};
    LSX_EXPECT_EQ(authenticate(Bytes(20, 0x0b), {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'}), expected);
}

LSX_TEST(Crypto, V1ReferenceBlocks)
{
    // Reference fixtures from independent implementations, never used to encrypt live data.
    Chunk block;
    block.compressed = block.gzip = true;
    block.raw_size = 1024;
    // gzip.compress(b'A' * 1024, mtime=0), no optional headers.
    block.payload = {0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x03,
                     0x73, 0x74, 0x1c, 0x05, 0xa3, 0x60, 0x14, 0x8c, 0x54, 0x00, 0x00,
                     0x1a, 0xfb, 0x37, 0xb7, 0x00, 0x04, 0x00, 0x00};
    LSX_EXPECT_EQ(unpackChunk(block, {}, false), Bytes(1024, 'A'));

    // OpenSSL AES-256-CBC and independent HMAC-SHA256 for the v1 chunk labels.
    Bytes key(32);
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<std::uint8_t>(i);
    block.compressed = block.gzip = false;
    block.encrypted = true;
    block.raw_size = 5;
    block.payload = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                     0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
                     0x11, 0x13, 0x07, 0x4a, 0xad, 0xbd, 0x86, 0x43,
                     0x0d, 0x06, 0x86, 0xfb, 0xf9, 0xdc, 0x51, 0xd7,
                     0xf6, 0x35, 0xf9, 0xf1, 0xb4, 0xe2, 0x23, 0x02,
                     0x3d, 0xe4, 0xb0, 0xc4, 0x80, 0xec, 0xc4, 0x81,
                     0x3e, 0x45, 0x54, 0xa1, 0x13, 0x63, 0x02, 0x00,
                     0xc9, 0x76, 0x6a, 0xc1, 0x70, 0xb0, 0x1c, 0x6b};
    const Bytes text{'h', 'e', 'l', 'l', 'o'};
    LSX_EXPECT_EQ(unpackChunk(block, key, true), text);
}

LSX_TEST(Crypto, RepackPreservesState)
{
    const auto key = randomBytes(32);
    Chunk chunk;
    chunk.transfer_id = "batch";
    chunk.rel_path = "data.bin";
    chunk.offset = 4096;
    chunk.payload.assign(1024, 'A');
    packChunk(chunk, chunk.payload, key, true, true);
    LSX_EXPECT_TRUE(chunk.encrypted && chunk.compressed && chunk.gzip);
    LSX_EXPECT_EQ(unpackChunk(chunk, key, true), Bytes(1024, 'A'));
    LSX_EXPECT_EQ(chunk.offset, 4096u);
    const auto saved = encode(chunk);
    bool needsKey = false;
    try {
        packChunk(chunk, {'a'}, {}, true); // local configuration not yet paired
    } catch (const std::runtime_error&) {
        needsKey = true;
    }
    LSX_EXPECT_TRUE(needsKey);
    LSX_EXPECT_EQ(encode(chunk), saved);
    packChunk(chunk, {'b'}, {}, false, true);
    LSX_EXPECT_TRUE(!chunk.encrypted && !chunk.compressed && !chunk.gzip);
    LSX_EXPECT_EQ(unpackChunk(chunk, {}, false), Bytes{'b'});
    LSX_EXPECT_EQ(chunk.transfer_id, "batch");
    LSX_EXPECT_EQ(chunk.rel_path, "data.bin");
    LSX_EXPECT_EQ(chunk.offset, 4096u);
}

namespace {
void checkSingleStream(bool gzip)
{
    // v1 permits one DEFLATE stream (or one gzip member), not a concatenation.
    Chunk chunk;
    const Bytes raw(4096, 'A');
    packChunk(chunk, raw, {}, false, gzip);
    LSX_EXPECT_TRUE(chunk.compressed && chunk.gzip == gzip);
    LSX_EXPECT_EQ(unpackChunk(chunk, {}, false), raw);

    const auto stream = chunk.payload;
    chunk.payload.insert(chunk.payload.end(), stream.begin(), stream.end());
    bool rejected = false;
    try {
        (void)unpackChunk(chunk, {}, false);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    LSX_EXPECT_TRUE(rejected);
}
} // namespace

LSX_TEST(Crypto, OneDeflateStreamPerChunk) { checkSingleStream(false); }
LSX_TEST(Crypto, OneGzipMemberPerChunk) { checkSingleStream(true); }
