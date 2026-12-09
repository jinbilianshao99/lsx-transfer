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
