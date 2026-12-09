#include "test_framework.h"
#include "core/Protocol.h"

#include <random>

using namespace lsx::transfer;

LSX_TEST(Protocol, Roundtrip)
{
    Offer expected{"abc-123", {{"资料 a.txt", 100, "deadbeef"}}, 100};
    Offer actual;
    Frame frame;
    LSX_EXPECT_TRUE(decodeFrame(encodeFrame(MsgType::Offer, encode(expected)), frame));
    LSX_EXPECT_EQ(frame.type, MsgType::Offer);
    LSX_EXPECT_TRUE(decode(frame.payload, actual));
    LSX_EXPECT_EQ(actual.transfer_id, expected.transfer_id);
    LSX_EXPECT_EQ(actual.total_bytes, expected.total_bytes);
    LSX_EXPECT_EQ(actual.files.size(), 1u);
    LSX_EXPECT_EQ(actual.files[0].rel_path, expected.files[0].rel_path);
    LSX_EXPECT_EQ(actual.files[0].size, expected.files[0].size);
    LSX_EXPECT_EQ(actual.files[0].sha256, expected.files[0].sha256);

    Chunk chunk{"abc-123", "资料 a.txt", 32, 2, {10, 20}, true, true}, decoded;
    LSX_EXPECT_TRUE(decode(encode(chunk), decoded));
    LSX_EXPECT_EQ(decoded.payload, chunk.payload);
    LSX_EXPECT_EQ(decoded.offset, chunk.offset);
    LSX_EXPECT_TRUE(decoded.compressed && decoded.encrypted);
}

LSX_TEST(Protocol, RejectsTruncation)
{
    const Offer expected{"abc-123", {{"a.txt", 100, "deadbeef"}}, 100};
    const auto payload = encode(expected);
    const auto full = encodeFrame(MsgType::Offer, payload);
    for (std::size_t n = 0; n < payload.size(); ++n) {
        Offer result;
        LSX_EXPECT_TRUE(!decode(Bytes(payload.begin(), payload.begin() + n), result));
    }
    Frame frame;
    for (std::size_t n = 0; n < full.size(); ++n) {
        LSX_EXPECT_TRUE(!decodeFrame(Bytes(full.begin(), full.begin() + n), frame));
    }
    LSX_EXPECT_TRUE(!decodeFrame({0x10, 255, 255, 255, 255}, frame));
}

LSX_TEST(Protocol, RandomInput)
{
    std::mt19937 random(3197);
    for (int i = 0; i < 100000; ++i) {
        Bytes bytes(random() % 512);
        for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random());
        Frame frame;
        Offer offer;
        DeviceInfo device;
        Chunk chunk;
        OfferAck ack;
        ChunkAck chunkAck;
        decodeFrame(bytes, frame);
        decode(bytes, offer);
        decode(bytes, device);
        decode(bytes, chunk);
        decode(bytes, ack);
        decode(bytes, chunkAck);
    }
}
