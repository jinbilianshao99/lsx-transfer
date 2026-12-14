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

LSX_TEST(Protocol, V1WireBytes)
{
    // Expected bytes are independent of the library's own reader and writer.
    const Bytes ack{0x21, 8, 0, 0, 0, 8, 7, 6, 5, 4, 3, 2, 1};
    const Bytes body = encode(ChunkAck{0x0102030405060708ull});
    LSX_EXPECT_EQ(encodeFrame(MsgType::ChunkAck, body), ack);
    const Bytes macInput{0x21, 8, 0, 0, 0, 8, 7, 6, 5, 4, 3, 2, 1,
                         0x18, 0x17, 0x16, 0x15, 0x14, 0x13, 0x12, 0x11};
    LSX_EXPECT_EQ(frameMacInput(MsgType::ChunkAck, body, 0x1112131415161718ull), macInput);
    Frame decoded;
    ChunkAck confirmation;
    LSX_EXPECT_TRUE(decodeFrame(ack, decoded) && decode(decoded.payload, confirmation));
    LSX_EXPECT_EQ(confirmation.next, 0x0102030405060708ull);

    // A UTF-8 name with 130 bytes needs a two-byte LEB128 length prefix.
    const std::string name = "文" + std::string(127, 'a');
    const Offer offer{std::string(64, '1'), {{name, 3, std::string(64, '2')}}, 3};
    Bytes bytes;
    bytes.reserve(64 + 1 + 3 + name.size() + 8 + 64 + 8);
    bytes.push_back(0x40);
    bytes.insert(bytes.end(), 64, '1');
    bytes.insert(bytes.end(), {1, 0x82, 0x01, 0xe6, 0x96, 0x87});
    bytes.insert(bytes.end(), 127, 'a');
    bytes.insert(bytes.end(), {3, 0, 0, 0, 0, 0, 0, 0, 0x40});
    bytes.insert(bytes.end(), 64, '2');
    bytes.insert(bytes.end(), {3, 0, 0, 0, 0, 0, 0, 0});
    LSX_EXPECT_EQ(encode(offer), bytes);
    Offer read;
    LSX_EXPECT_TRUE(decode(bytes, read));
    LSX_EXPECT_EQ(read.files.size(), 1u);
    LSX_EXPECT_EQ(read.files[0].rel_path, name);
}

LSX_TEST(Protocol, OfferByteBudget)
{
    // 75 bytes of header/totals; each file takes 75 bytes plus its UTF-8 name.
    // 10,000 distinct file names, 344 or 345 bytes each, exactly fill a v1 offer.
    std::string prefix;
    for (int i = 0; i < 113; ++i) prefix += "文";
    Offer batch;
    for (unsigned i = 0; i < 10000; ++i)
        batch.files.push_back({prefix + std::to_string(10000 + i) + (i < 4197 ? "a" : ""), 0, {}});
    checkOfferBudget(batch.files); // no hashing or disk access needed
    batch.transfer_id.assign(64, '1');
    for (auto& file : batch.files) file.sha256.assign(64, '2');
    LSX_EXPECT_EQ(encode(batch).size(), maxFrameSize - frameTagSize);
    batch.files.back().rel_path += "b";
    bool split = false;
    try {
        checkOfferBudget(batch.files);
    } catch (const std::runtime_error& error) {
        split = std::string(error.what()).find("分批") != std::string::npos;
    }
    LSX_EXPECT_TRUE(split);
}

LSX_TEST(Protocol, IdentityBeforeAndAfterBinding)
{
    DeviceInfo local{"sample-1", "本机", "", 0, 0};
    bool awaitingPort = false;
    try {
        checkWireIdentity(local);
    } catch (const std::runtime_error&) {
        awaitingPort = true;
    }
    LSX_EXPECT_TRUE(awaitingPort);
    local.tcp_port = 45679;
    DeviceInfo decoded;
    LSX_EXPECT_TRUE(decode(encode(local), decoded));
    LSX_EXPECT_EQ(decoded.device_id, local.device_id);
    LSX_EXPECT_EQ(decoded.name, local.name);
    LSX_EXPECT_EQ(decoded.tcp_port, local.tcp_port);
}

LSX_TEST(Protocol, PublicErrorText)
{
    const auto first = peerErrorPayload("无法读取文件：接收目录/资料.txt");
    const auto second = peerErrorPayload("文件读取失败：其他目录/照片.jpg");
    LSX_EXPECT_EQ(first, second);
    LSX_EXPECT_EQ(std::string(first.begin(), first.end()), "E_RECEIVE 接收失败，请在接收端查看详情");
    const auto declined = peerErrorPayload("接收方拒绝剪贴板");
    LSX_EXPECT_EQ(std::string(declined.begin(), declined.end()), "E_DECLINED 接收方拒绝请求");
    const auto policy = peerErrorPayload("对端未启用加密");
    LSX_EXPECT_TRUE(std::string(policy.begin(), policy.end()).find("E_ENCRYPTION ") == 0);
}

LSX_TEST(Protocol, V1ManifestDigestAndTaggedFrames)
{
    const std::string sender = "device-a";
    const Offer wire{std::string(64, 'a'), {{"文档.txt", 5, std::string(64, 'b')}}, 5};
    auto previous = wire;
    previous.transfer_id = sender;
    LSX_EXPECT_EQ(encodeOfferWithId(wire, sender), encode(previous));
    LSX_EXPECT_EQ(wire.transfer_id, std::string(64, 'a'));

    // A 128-byte payload is exactly the first two-byte LEB128 length.
    const Chunk chunk{"batch", "name", 0x0102, 128, Bytes(128, 'A')};
    Bytes body{5, 'b', 'a', 't', 'c', 'h', 4, 'n', 'a', 'm', 'e',
               2, 1, 0, 0, 0, 0, 0, 0, 128, 0, 0, 0, 0, 0x80, 1};
    body.insert(body.end(), 128, 'A');
    LSX_EXPECT_EQ(encode(chunk), body);

    const Bytes tag(frameTagSize, 0x57);
    LSX_EXPECT_EQ(encodeTaggedFrame(MsgType::Complete, {}, tag), encodeFrame(MsgType::Complete, tag));
    const auto framed = encodeTaggedFrame(MsgType::DataChunk, body, tag);
    auto oldBody = body;
    oldBody.insert(oldBody.end(), tag.begin(), tag.end());
    LSX_EXPECT_EQ(framed, encodeFrame(MsgType::DataChunk, oldBody));
    Frame decoded;
    LSX_EXPECT_TRUE(decodeFrame(framed, decoded));
    LSX_EXPECT_EQ(decoded.payload, oldBody);
}

LSX_TEST(Protocol, PeerErrorTextDropsControlBytes)
{
    // A key-holding peer controls this text; it is printed and stored, so escapes must not survive.
    const Bytes hostile{'E', 'R', 'R', '\x1b', '[', '2', 'J', '\r', '\n', '\x07', '\t', 'o', 'k'};
    LSX_EXPECT_EQ(peerErrorText(hostile), std::string("ERR[2J\tok"));
    LSX_EXPECT_EQ(peerErrorText({}), std::string());
}
