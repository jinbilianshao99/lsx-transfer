#include "test_framework.h"
#include "core/Crypto.h"
#include "core/FilePath.h"
#include "core/Transfer.h"

#include <array>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <random>
#include <thread>

using namespace lsx::transfer;
namespace fs = std::filesystem;

namespace {
struct Fixture {
    Fixture() : root(fs::temp_directory_path() / fs::u8path("lsx-transfer-" + randomId()))
    {
        fs::create_directories(root);
    }

    ~Fixture()
    {
        std::error_code error;
        fs::remove_all(ioPath(root), error);
        if (error) std::cerr << error.message() << '\n';
    }

    fs::path create(const std::string& name, std::size_t size)
    {
        const auto path = root / fs::u8path(name);
        fs::create_directories(ioPath(path.parent_path()));
        std::ofstream file(ioPath(path), std::ios::binary);
        std::mt19937 generator(123456);
        Bytes raw(chunkSize);
        while (size) {
            const auto count = std::min(raw.size(), size);
            for (std::size_t i = 0; i < count; ++i) raw[i] = static_cast<std::uint8_t>(generator());
            file.write(reinterpret_cast<const char*>(raw.data()), count);
            size -= count;
        }
        file.close();
        LSX_EXPECT_TRUE(file.good());
        return path;
    }

    fs::path result(const fs::path& src)
    {
        for (const auto& entry : fs::directory_iterator(ioPath(inbox))) {
            if (entry.path().filename().u8string().front() == '.') continue;
            auto candidate = entry.path() / src.filename();
            if (fs::exists(candidate)) return candidate;
        }
        return {};
    }

    fs::path root;
    fs::path inbox = root / "inbox";
    TransferOptions options{randomBytes(32), true, chunkSize, 3};
    DeviceInfo sendDevice{randomId(), "Sender", "127.0.0.1", 45679, 0};
    DeviceInfo recvDevice{randomId(), "Receiver", "127.0.0.1", 0, 0};
};

TransferCallbacks acceptEverything()
{
    TransferCallbacks callbacks;
    callbacks.accept = [](const ReceiveRequest&) { return true; };
    return callbacks;
}
}

LSX_TEST(Transfer, TenMiBUnicodeAndEmptyFile)
{
    Fixture fixture;
    const auto file = fixture.create("资料 with spaces.bin", 10 * 1024 * 1024);
    const auto empty = fixture.create("empty.txt", 0);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto result = sender.sendFiles(fixture.recvDevice, {file, empty});
    if (result.status != "ok") std::cerr << result.error << '\n';
    LSX_EXPECT_EQ(result.status, "ok");
    LSX_EXPECT_EQ(sha256File(file), sha256File(fixture.result(file)));
    LSX_EXPECT_EQ(fs::file_size(fixture.result(empty)), 0u);
}

LSX_TEST(Transfer, DisconnectAndResume)
{
    Fixture fixture;
    const auto file = fixture.create("resume.bin", chunkSize * 4 + 10);
    std::atomic<bool> cancel{false};
    std::uint64_t firstProgress = 0;
    bool resumed = false;
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t count) {
        if (!resumed && count >= chunkSize) cancel = true;
        if (resumed && firstProgress == 0) firstProgress = count;
    };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    LSX_EXPECT_EQ(sender.sendFiles(fixture.recvDevice, {file}, &cancel).status, "partial");
    receiver.stop();
    LSX_EXPECT_TRUE(fixture.result(file).empty());
    receiver.listen(fixture.inbox);
    cancel = false;
    resumed = true;
    LSX_EXPECT_EQ(sender.sendFiles(fixture.recvDevice, {file}, &cancel).status, "ok");
    LSX_EXPECT_EQ(firstProgress, chunkSize);
    LSX_EXPECT_EQ(sha256File(fixture.result(file)), sha256File(file));
}

LSX_TEST(Transfer, ParallelAndClipboard)
{
    Fixture fixture;
    auto callbacks = acceptEverything();
    std::string received;
    std::mutex clipboardMutex;
    callbacks.clipboard = [&](const DeviceInfo&, const std::string& text) {
        std::lock_guard<std::mutex> lock(clipboardMutex);
        received = text;
    };
    TransferManager receiver(fixture.recvDevice, fixture.options, callbacks);
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    const std::array files{
        fixture.create("parallel-A", chunkSize * 2), fixture.create("parallel-B", chunkSize * 2),
        fixture.create("parallel-C", chunkSize * 2)};
    TransferManager sender(fixture.sendDevice, fixture.options);
    std::array<std::future<TransferRecord>, 3> tasks;
    for (std::size_t i = 0; i < files.size(); ++i) {
        tasks[i] = std::async(std::launch::async, [&, i] {
            return sender.sendFiles(fixture.recvDevice, {files[i]});
        });
    }
    for (std::size_t i = 0; i < files.size(); ++i) {
        LSX_EXPECT_EQ(tasks[i].get().status, "ok");
        LSX_EXPECT_EQ(sha256File(fixture.result(files[i])), sha256File(files[i]));
    }
    const std::string text = "剪贴板测试 🖥";
    LSX_EXPECT_EQ(sender.sendClipboard(fixture.recvDevice, text).status, "ok");
    std::lock_guard<std::mutex> lock(clipboardMutex);
    LSX_EXPECT_EQ(received, text);
}

LSX_TEST(Transfer, WrongKeyDoesNotPublish)
{
    Fixture fixture;
    const auto file = fixture.create("secret.bin", 16);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    fixture.options.key = randomBytes(32);
    TransferManager sender(fixture.sendDevice, fixture.options);
    LSX_EXPECT_EQ(sender.sendFiles(fixture.recvDevice, {file}).status, "failed");
    LSX_EXPECT_TRUE(fs::is_empty(fixture.inbox));
}

LSX_TEST(Transfer, LongWindowsPathsAndGzip)
{
    Fixture fixture;
    fixture.options.gzip = true;
    const auto file = fixture.create(std::string(132, 'a') + "/" + std::string(132, 'b') +
                                     "/文件 2026.txt", 0);
    fs::resize_file(ioPath(file), chunkSize + 2);
    fixture.inbox = fixture.root / std::string(131, 'c') / std::string(131, 'd') / "Inbox";
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto result = sender.sendFiles(fixture.recvDevice, {file});
    if (result.status != "ok") std::cerr << result.error << '\n';
    LSX_EXPECT_EQ(result.status, "ok");
    const auto digest = sha256File(file);
    const Offer manifest{fixture.sendDevice.device_id,
                         {{file.filename().u8string(), chunkSize + 2, digest}}, chunkSize + 2};
    const auto id = sha256Text(encode(manifest));
    const auto batch = fixture.inbox / fs::u8path(id);
    const auto received = batch / file.filename();
    LSX_EXPECT_TRUE(received.native().size() > 260);
    LSX_EXPECT_EQ(sha256File(received), digest);
    const auto locks = fixture.inbox / ".lsx-transfer-locks";
    for (const auto& path : {received, batch, locks / id, locks, fixture.inbox,
                             fixture.inbox.parent_path(), fixture.inbox.parent_path().parent_path(), file,
                             file.parent_path(), file.parent_path().parent_path()})
        fs::remove(ioPath(path));
}

LSX_TEST(Transfer, SharedDestinationSerializesTheSameBatch)
{
    Fixture fixture;
    const auto file = fixture.create("shared.txt", chunkSize + 1);
    std::promise<void> arrived;
    std::promise<void> release;
    auto ready = arrived.get_future();
    auto proceed = release.get_future();
    std::atomic<bool> paused{false};

    auto callbacks = acceptEverything();
    callbacks.progress = [&](const TransferRecord&, std::uint64_t) {
        if (!paused.exchange(true)) {
            arrived.set_value();
            proceed.wait_for(std::chrono::seconds(15));
        }
    };
    TransferManager first(fixture.recvDevice, fixture.options, callbacks);
    first.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = first.port();

    auto secondDevice = fixture.recvDevice;
    secondDevice.device_id = randomId();
    secondDevice.tcp_port = 0;
    TransferManager second(secondDevice, fixture.options, acceptEverything());
    second.listen(fixture.inbox);
    secondDevice.tcp_port = second.port();

    TransferManager sender(fixture.sendDevice, fixture.options);
    auto firstSend = std::async(std::launch::async, [&] {
        return sender.sendFiles(fixture.recvDevice, {file});
    });
    const auto firstHasLock = ready.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    TransferRecord secondResult;
    if (firstHasLock) secondResult = sender.sendFiles(secondDevice, {file});
    release.set_value();
    LSX_EXPECT_TRUE(firstHasLock);
    LSX_EXPECT_EQ(secondResult.status, "failed");
    LSX_EXPECT_EQ(firstSend.get().status, "ok");
    LSX_EXPECT_EQ(sha256File(fixture.result(file)), sha256File(file));
}

#ifdef LSX_TRANSFER_WITH_UDT
LSX_TEST(Transfer, HruftFilesAndResume)
{
    Fixture fixture;
    const auto file = fixture.create("弱网 续传.bin", chunkSize * 9 + 11);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    LSX_EXPECT_TRUE(receiver.weakListening());
    fixture.recvDevice.tcp_port = receiver.port();

    fixture.options.transport = FileTransport::Hruft;
    std::atomic<bool> cancel{false};
    TransferCallbacks callbacks;
    std::uint64_t resumeOffset = 0;
    bool firstSend = true;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t bytes) {
        if (firstSend && bytes >= chunkSize) cancel = true;
        if (!firstSend && resumeOffset == 0) resumeOffset = bytes;
    };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    auto interrupted = sender.sendFiles(fixture.recvDevice, {file}, &cancel);
    if (interrupted.status != "partial") std::cerr << interrupted.error << '\n';
    LSX_EXPECT_EQ(interrupted.status, "partial");
    receiver.stop();
    receiver.listen(fixture.inbox);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!receiver.weakListening() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    LSX_EXPECT_TRUE(receiver.weakListening());
    cancel = false;
    firstSend = false;
    const auto retried = sender.sendFiles(fixture.recvDevice, {file}, &cancel);
    if (retried.status != "ok") std::cerr << retried.error << '\n';
    LSX_EXPECT_EQ(retried.status, "ok");
    LSX_EXPECT_TRUE(resumeOffset >= chunkSize);
    LSX_EXPECT_EQ(sha256File(fixture.result(file)), sha256File(file));
}
#endif
