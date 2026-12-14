#include "test_framework.h"
#include "core/Crypto.h"
#include "core/FilePath.h"
#include "core/Transfer.h"

#include <array>
#include <fstream>
#include <future>
#include <iostream>
#include <mutex>
#include <optional>
#include <random>
#include <thread>

using namespace lsx::transfer;
namespace fs = std::filesystem;

namespace {
struct Fixture {
    Fixture() : root(fs::temp_directory_path() / fs::u8path("lsx-transfer-" + randomId()))
    {
        options.loopback_only = true;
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

// Tests in this binary run sequentially. Restore the process directory before
// the temporary tree is removed, even after a failed assertion.
struct ScopedDirectory {
    const fs::path original = fs::current_path();
    explicit ScopedDirectory(const fs::path& path) { fs::current_path(path); }
    ~ScopedDirectory()
    {
        std::error_code ec;
        fs::current_path(original, ec);
        if (ec) std::cerr << ec.message() << '\n';
    }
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
    std::optional<std::uint64_t> firstProgress;
    bool resumed = false;
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t count) {
        if (!resumed && count >= chunkSize) cancel = true;
        if (resumed && !firstProgress.has_value()) firstProgress = count;
    };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    const auto interrupted = sender.sendFiles(fixture.recvDevice, {file}, &cancel);
    LSX_EXPECT_EQ(interrupted.status, "partial");
    receiver.stop();
    LSX_EXPECT_TRUE(fixture.result(file).empty());
    const auto partial = fixture.inbox / (".partial-" + interrupted.transfer_id) / file.filename();
    const auto saved = fs::file_size(partial);
    LSX_EXPECT_EQ(saved, chunkSize);
    receiver.listen(fixture.inbox);
    cancel = false;
    resumed = true;
    LSX_EXPECT_EQ(sender.sendFiles(fixture.recvDevice, {file}, &cancel).status, "ok");
    LSX_EXPECT_TRUE(firstProgress.has_value());
    LSX_EXPECT_EQ(*firstProgress, saved);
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

LSX_TEST(Transfer, CallbackStopAndRestart)
{
    Fixture fixture;
    TransferManager* manager = nullptr;
    TransferRecord received;
    unsigned applied = 0;
    auto callbacks = acceptEverything();
    callbacks.clipboard = [&](const DeviceInfo&, const std::string&) {
        if (++applied == 1) manager->stop(); // 当前回调只请求停止，不同步等待自己
    };
    callbacks.finished = [&](const TransferRecord& record) { received = record; };
    TransferManager receiver(fixture.recvDevice, fixture.options, callbacks);
    manager = &receiver;
    TransferManager sender(fixture.sendDevice, fixture.options);
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    LSX_EXPECT_TRUE(receiver.listening());
    const auto sent = sender.sendClipboard(fixture.recvDevice, "首次");
    receiver.stop();
    LSX_EXPECT_EQ(sent.status, "unconfirmed");
    LSX_EXPECT_EQ(diagnoseTransfer(sent).code, "unconfirmed");
    LSX_EXPECT_EQ(diagnoseTransfer(received).code, "committed_unconfirmed");
    LSX_EXPECT_TRUE(sent.clipboard && received.clipboard);
    LSX_EXPECT_EQ(received.status, "committed_unconfirmed");
    LSX_EXPECT_EQ(applied, 1u);
    LSX_EXPECT_TRUE(!receiver.listening() && !receiver.weakListening() && !receiver.receiving());
    LSX_EXPECT_TRUE(receiver.listenerError().empty());
    receiver.listen(fixture.inbox);
    LSX_EXPECT_EQ(sender.sendClipboard(fixture.recvDevice, "第二次").status, "ok");
    receiver.stop();
    LSX_EXPECT_EQ(received.status, "ok");
    LSX_EXPECT_EQ(applied, 2u);
}

LSX_TEST(Transfer, ClipboardFailureDoesNotAcknowledgeOrStopService)
{
    Fixture fixture;
    auto callbacks = acceptEverything();
    callbacks.clipboard = [](const DeviceInfo&, const std::string& text) {
        if (text == "first") throw std::runtime_error("本地写入失败：private-output.txt");
    };
    callbacks.finished = [](const TransferRecord&) { throw 1; };
    TransferManager receiver(fixture.recvDevice, fixture.options, callbacks);
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto first = sender.sendClipboard(fixture.recvDevice, "first");
    LSX_EXPECT_EQ(first.status, "failed");
    LSX_EXPECT_TRUE(first.error.find("private-output.txt") == std::string::npos);
    LSX_EXPECT_TRUE(receiver.listening());
    LSX_EXPECT_EQ(sender.sendClipboard(fixture.recvDevice, "").status, "ok");
}

LSX_TEST(Transfer, DelayedDirectoryAndWindowedMultiFileResume)
{
    Fixture fixture;
    fixture.options.block_size = 8192;
    fixture.options.tcp_window = 4;
    const std::vector<fs::path> files{
        fixture.create("first", 913), fixture.create("second", 65549), fixture.create("empty", 0)};
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    bool failed = false;
    try {
        receiver.listen(files[0], true);
    } catch (const std::exception&) {
        failed = true;
    }
    LSX_EXPECT_TRUE(failed && !receiver.listening() && !receiver.listenerError().empty());
    receiver.listen(fixture.inbox, true);
    LSX_EXPECT_TRUE(receiver.listening() && receiver.listenerError().empty());
    LSX_EXPECT_TRUE(!fs::exists(fixture.inbox));
    fixture.recvDevice.tcp_port = receiver.port();
    std::atomic<bool> cancel{false};
    bool firstSend = true;
    std::optional<std::uint64_t> initial;
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t count) {
        if (firstSend && count > 913) cancel = true;
        if (!firstSend && !initial.has_value()) initial = count;
    };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    const auto interrupted = sender.sendFiles(fixture.recvDevice, files, &cancel);
    LSX_EXPECT_EQ(interrupted.status, "partial");
    receiver.stop();
    const auto stage = fixture.inbox / (".partial-" + interrupted.transfer_id);
    std::uint64_t saved = 0;
    for (const auto& path : files) saved += fs::file_size(stage / path.filename());
    LSX_EXPECT_TRUE(saved >= 913 + 8192 && saved < interrupted.total_bytes);
    cancel = false;
    firstSend = false;
    receiver.listen(fixture.inbox);
    const auto retried = sender.sendFiles(fixture.recvDevice, files);
    LSX_EXPECT_EQ(retried.status, "ok");
    LSX_EXPECT_EQ(retried.transfer_id, interrupted.transfer_id);
    LSX_EXPECT_TRUE(initial.has_value());
    LSX_EXPECT_EQ(*initial, saved);
    for (const auto& file : files) LSX_EXPECT_EQ(sha256File(file), sha256File(fixture.result(file)));
    initial.reset();
    LSX_EXPECT_EQ(sender.sendFiles(fixture.recvDevice, files).status, "ok");
    LSX_EXPECT_TRUE(initial.has_value());
    LSX_EXPECT_EQ(*initial, retried.total_bytes);
}

LSX_TEST(Transfer, UnlistedStageItemsAreKeptOutOfPublishedBatch)
{
    Fixture fixture;
    const auto file = fixture.create("report.txt", 8192);
    std::atomic<bool> cancel{false};
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t count) {
        if (count) cancel = true;
    };
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    const auto interrupted = sender.sendFiles(fixture.recvDevice, {file}, &cancel);
    LSX_EXPECT_EQ(interrupted.status, "partial");
    receiver.stop();
    const auto notes = fixture.inbox / (".partial-" + interrupted.transfer_id) / "notes.txt";
    std::ofstream(notes) << "local notes";
    receiver.listen(fixture.inbox);
    const auto retried = sender.sendFiles(fixture.recvDevice, {file});
    receiver.stop();
    LSX_EXPECT_EQ(retried.status, "partial");
    LSX_EXPECT_TRUE(fs::exists(notes));
    LSX_EXPECT_TRUE(fixture.result(file).empty());
}

LSX_TEST(Transfer, ChangedSourceNeedsNewManifest)
{
    Fixture fixture;
    const auto file = fixture.create("growing.log", 64);
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t count) {
        if (!count) std::ofstream(file, std::ios::app) << "new line\n";
    };
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    const auto result = sender.sendFiles(fixture.recvDevice, {file});
    receiver.stop();
    LSX_EXPECT_EQ(result.status, "partial");
    LSX_EXPECT_TRUE(result.error.find("源文件已改变") != std::string::npos);
    LSX_EXPECT_TRUE(fixture.result(file).empty());
}

LSX_TEST(Transfer, SelectionMatchesFlatManifestRules)
{
    Fixture fixture;
    const auto first = fixture.create("alpha/report.txt", 3);
    const auto second = fixture.create("beta/Report.TXT", 4);
    // Names alone are enough to validate a preview. No file reads or connection.
    checkFileSelection({first, fixture.root / "new.txt"});
    std::string reason;
    try {
        checkFileSelection({first, second});
    } catch (const std::runtime_error& error) {
        reason = error.what();
    }
    LSX_EXPECT_TRUE(reason.find("同名") != std::string::npos);
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto rejected = sender.sendFiles(fixture.recvDevice, {first, second});
    LSX_EXPECT_EQ(rejected.status, "failed");
    LSX_EXPECT_EQ(rejected.error, reason);
    LSX_EXPECT_TRUE(rejected.transfer_id.empty());
    LSX_EXPECT_EQ(rejected.file_count, 2u);
    LSX_EXPECT_TRUE(!fs::exists(fixture.inbox));
}

LSX_TEST(Transfer, EmptyBatchMembersAndRepeat)
{
    Fixture fixture;
    std::vector<fs::path> paths;
    for (int i = 0; i < 64; ++i) paths.push_back(fixture.create("empty-" + std::to_string(i), 0));
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto first = sender.sendFiles(fixture.recvDevice, paths);
    LSX_EXPECT_EQ(first.status, "ok");
    LSX_EXPECT_EQ(first.total_bytes, 0u);
    LSX_EXPECT_EQ(first.file_count, paths.size());
    const auto repeated = sender.sendFiles(fixture.recvDevice, paths);
    receiver.stop();
    LSX_EXPECT_EQ(repeated.status, "ok");
    LSX_EXPECT_EQ(repeated.transfer_id, first.transfer_id);
    for (const auto& path : paths)
        LSX_EXPECT_EQ(fs::file_size(fixture.inbox / first.transfer_id / path.filename()), 0u);
}

LSX_TEST(Transfer, RepeatedBatchRechecksPublishedContentsAtCommit)
{
    Fixture fixture;
    const auto file = fixture.create("report.txt", 8);
    TransferManager sender(fixture.sendDevice, fixture.options);
    auto callbacks = acceptEverything();
    const std::string edit = "local v2";
    bool edited = false;
    TransferRecord received;
    callbacks.progress = [&](const TransferRecord& record, std::uint64_t) {
        const auto published = fixture.inbox / record.transfer_id / file.filename();
        if (!fs::exists(published)) return;
        // The offset response is not a receipt. A local edit during a retry
        // must neither be silently accepted nor truncated like a partial file.
        const auto modified = fs::last_write_time(published);
        std::ofstream output(published, std::ios::binary);
        output << edit;
        output.close();
        fs::last_write_time(published, modified);
        edited = output.good();
    };
    callbacks.finished = [&](const TransferRecord& record) { received = record; };
    TransferManager receiver(fixture.recvDevice, fixture.options, callbacks);
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    const auto first = sender.sendFiles(fixture.recvDevice, {file});
    receiver.stop();
    LSX_EXPECT_EQ(first.status, "ok");
    receiver.listen(fixture.inbox);
    const auto retry = sender.sendFiles(fixture.recvDevice, {file});
    receiver.stop();
    const auto published = fixture.inbox / first.transfer_id / file.filename();
    LSX_EXPECT_TRUE(edited);
    LSX_EXPECT_EQ(sha256File(published), sha256Text(Bytes(edit.begin(), edit.end())));
    LSX_EXPECT_EQ(retry.status, "partial");
    LSX_EXPECT_EQ(received.status, "failed");
    LSX_EXPECT_EQ(received.diagnostic.code, "published_conflict");
    LSX_EXPECT_EQ(received.diagnostic.stage, "storage");
    LSX_EXPECT_TRUE(received.diagnostic.hint.find("空目录") != std::string::npos);
    LSX_EXPECT_TRUE(!fs::exists(fixture.inbox / (".partial-" + first.transfer_id)));
    LSX_EXPECT_TRUE(retry.error.find("E_RECEIVE") == 0);
    LSX_EXPECT_TRUE(received.error.find("内容不同") != std::string::npos);
}

LSX_TEST(Transfer, ReceiveCallbacksKeepAuthenticatedIdentityAndObservedAddress)
{
    Fixture fixture;
    fixture.sendDevice.ip.clear(); // The wire identity need not advertise an address.
    const auto file = fixture.create("file", 1);
    DeviceInfo filePeer, clipboardPeer, appliedPeer;
    auto callbacks = acceptEverything();
    callbacks.accept = [&](const ReceiveRequest& request) {
        (request.clipboard ? clipboardPeer : filePeer) = request.peer;
        return true;
    };
    callbacks.clipboard = [&](const DeviceInfo& peer, const std::string&) { appliedPeer = peer; };
    TransferManager receiver(fixture.recvDevice, fixture.options, callbacks);
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferManager sender(fixture.sendDevice, fixture.options);
    LSX_EXPECT_EQ(sender.sendFiles(fixture.recvDevice, {file}).status, "ok");
    fixture.options.transport = FileTransport::Hruft; // Clipboard always uses TCP, even without UDT.
    TransferManager clipboardSender(fixture.sendDevice, fixture.options);
    LSX_EXPECT_EQ(clipboardSender.sendClipboard(fixture.recvDevice, "text").status, "ok");
    receiver.stop();
    for (const auto& peer : {filePeer, clipboardPeer, appliedPeer}) {
        LSX_EXPECT_EQ(peer.ip, "127.0.0.1");
        LSX_EXPECT_EQ(peer.name, fixture.sendDevice.name);
        LSX_EXPECT_EQ(peer.device_id, fixture.sendDevice.device_id);
        LSX_EXPECT_EQ(peer.tcp_port, fixture.sendDevice.tcp_port);
        LSX_EXPECT_TRUE(peer.last_seen_ms > 0);
    }
}

LSX_TEST(Transfer, FileTransportPreflightBeforeReadingSources)
{
    Fixture fixture;
    fixture.recvDevice.tcp_port = 45678; // UDP discovery, never an HRUFT listener.
    fixture.options.transport = FileTransport::Hruft;
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto rejected = sender.sendFiles(fixture.recvDevice, {fixture.root / "missing.txt"});
    LSX_EXPECT_EQ(rejected.status, "failed");
    LSX_EXPECT_TRUE(rejected.error.find(hruftAvailable() ? "45678" : "HRUFT") != std::string::npos);
    LSX_EXPECT_TRUE(rejected.transfer_id.empty());
}

LSX_TEST(Transfer, RelativeDestinationBoundAtListen)
{
    Fixture fixture;
    const auto file = fixture.create("document.txt", 19);
    const auto next = fixture.root / "elsewhere";
    fs::create_directory(next);
    const ScopedDirectory restore(fixture.root);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen("inbox", true);
    fixture.recvDevice.tcp_port = receiver.port();
    LSX_EXPECT_TRUE(!fs::exists(fixture.inbox));
    fs::current_path(next);
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto result = sender.sendFiles(fixture.recvDevice, {file});
    receiver.stop();
    LSX_EXPECT_EQ(result.status, "ok");
    LSX_EXPECT_TRUE(!fs::exists(next / "inbox"));
    LSX_EXPECT_EQ(sha256File(file), sha256File(fixture.result(file)));
}

LSX_TEST(Transfer, RelativeSourceBoundBeforeProgress)
{
    Fixture fixture;
    const auto file = fixture.create("source.bin", chunkSize + 1);
    const auto next = fixture.root / "other";
    fs::create_directory(next);
    const ScopedDirectory restore(fixture.root);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t done) {
        if (!done) fs::current_path(next);
    };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    const auto result = sender.sendFiles(fixture.recvDevice, {file.filename()});
    receiver.stop();
    LSX_EXPECT_EQ(result.status, "ok");
    LSX_EXPECT_EQ(sha256File(file), sha256File(fixture.result(file)));
}

LSX_TEST(Transfer, ProgressCancellationBeforeSourceRecheck)
{
    Fixture fixture;
    const auto file = fixture.create("cancel.txt", 19);
    TransferManager receiver(fixture.recvDevice, fixture.options, acceptEverything());
    receiver.listen(fixture.inbox);
    fixture.recvDevice.tcp_port = receiver.port();
    std::atomic<bool> cancel{false};
    TransferCallbacks callbacks;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t done) {
        if (!done) {
            cancel = true;
            fs::rename(file, fixture.root / "moved.txt");
        }
    };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    const auto result = sender.sendFiles(fixture.recvDevice, {file}, &cancel);
    receiver.stop();
    LSX_EXPECT_EQ(result.status, "partial");
    LSX_EXPECT_EQ(result.error, "传输已取消");
    LSX_EXPECT_EQ(diagnoseTransfer(result).code, "cancelled");
    LSX_EXPECT_TRUE(fixture.result(file).empty());
}

LSX_TEST(Transfer, SenderRecordUsesVerifiedPeerNameAndConnectionIp)
{
    Fixture fixture;
    const auto file = fixture.create("record.bin", 11);
    fixture.recvDevice.ip.clear(); // Only the connection address belongs in the history.
    auto receive = acceptEverything();
    receive.clipboard = [](const DeviceInfo&, const std::string&) {};
    TransferManager receiver(fixture.recvDevice, fixture.options, receive);
    receiver.listen(fixture.inbox);
    const DeviceInfo direct{"", "127.0.0.1", "127.0.0.1", receiver.port(), 0};
    TransferCallbacks callbacks;
    std::vector<std::string> recordedNames;
    callbacks.finished = [&](const TransferRecord& record) { recordedNames.push_back(record.peer_name); };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    const auto files = sender.sendFiles(direct, {file});
    const auto clip = sender.sendClipboard(direct, "text");
    receiver.stop();
    LSX_EXPECT_EQ(recordedNames.size(), 2u);
    for (const auto& result : {files, clip}) {
        LSX_EXPECT_EQ(result.status, "ok");
        LSX_EXPECT_EQ(result.peer_ip, direct.ip);
        LSX_EXPECT_EQ(result.peer_name, fixture.recvDevice.name);
    }
    for (const auto& name : recordedNames) LSX_EXPECT_EQ(name, fixture.recvDevice.name);
}

LSX_TEST(Transfer, InvalidEndpointPrecedesSourceAccess)
{
    Fixture fixture;
    TransferManager sender(fixture.sendDevice, fixture.options);
    const auto file = sender.sendFiles(fixture.recvDevice, {fixture.root / "not-opened.txt"});
    LSX_EXPECT_EQ(file.status, "failed");
    LSX_EXPECT_TRUE(file.error.find("IPv4") != std::string::npos);
    LSX_EXPECT_TRUE(file.transfer_id.empty());
    const auto clip = sender.sendClipboard(fixture.recvDevice, "text");
    LSX_EXPECT_EQ(clip.status, "failed");
    LSX_EXPECT_EQ(clip.error, file.error);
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
    std::optional<std::uint64_t> resumeOffset;
    bool firstSend = true;
    callbacks.progress = [&](const TransferRecord&, std::uint64_t bytes) {
        if (firstSend && bytes >= chunkSize) cancel = true;
        if (!firstSend && !resumeOffset.has_value()) resumeOffset = bytes;
    };
    TransferManager sender(fixture.sendDevice, fixture.options, callbacks);
    auto interrupted = sender.sendFiles(fixture.recvDevice, {file}, &cancel);
    if (interrupted.status != "partial") std::cerr << interrupted.error << '\n';
    LSX_EXPECT_EQ(interrupted.status, "partial");
    receiver.stop();
    const auto partial = fixture.inbox / (".partial-" + interrupted.transfer_id) / file.filename();
    const auto saved = fs::file_size(partial);
    LSX_EXPECT_TRUE(saved >= chunkSize && saved < fs::file_size(file));
    receiver.listen(fixture.inbox);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!receiver.weakListening() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    LSX_EXPECT_TRUE(receiver.weakListening());
    cancel = false;
    firstSend = false;
    auto tcpOptions = fixture.options;
    tcpOptions.transport = FileTransport::Tcp;
    TransferManager tcpSender(fixture.sendDevice, tcpOptions);
    const auto other = fixture.create("concurrent-tcp.bin", chunkSize * 2);
    auto parallel = std::async(std::launch::async, [&] {
        return tcpSender.sendFiles(fixture.recvDevice, {other});
    });
    const auto retried = sender.sendFiles(fixture.recvDevice, {file}, &cancel);
    LSX_EXPECT_EQ(parallel.get().status, "ok");
    LSX_EXPECT_EQ(sha256File(fixture.result(other)), sha256File(other));
    if (retried.status != "ok") std::cerr << retried.error << '\n';
    LSX_EXPECT_EQ(retried.status, "ok");
    LSX_EXPECT_TRUE(resumeOffset.has_value());
    LSX_EXPECT_EQ(*resumeOffset, saved);
    LSX_EXPECT_EQ(sha256File(fixture.result(file)), sha256File(file));
}
#endif

LSX_TEST(Transfer, ProbeDoesNotOfferOrCreateHistory)
{
    Fixture f;
    std::atomic<unsigned> offered{0}, finished{0}, applied{0}, progress{0}, auth{0};
    TransferCallbacks callbacks;
    callbacks.authFailure = [&](const Diagnostic&) { ++auth; };
    callbacks.accept = [&](const ReceiveRequest&) { ++offered; return false; };
    callbacks.finished = [&](const TransferRecord&) { ++finished; };
    callbacks.progress = [&](const TransferRecord&, std::uint64_t) { ++progress; };
    callbacks.clipboard = [&](const DeviceInfo&, const std::string&) { ++applied; };
    TransferManager receiver(f.recvDevice, f.options, callbacks);
    receiver.listen(f.inbox, true);
    f.recvDevice.tcp_port = receiver.port();
    const auto check = checkConnection(f.recvDevice);
    LSX_EXPECT_TRUE(check.ok);
    LSX_EXPECT_EQ(check.stage, "handshake");
    LSX_EXPECT_EQ(check.code, "challenge_ok");
    LSX_EXPECT_TRUE(check.hint.find("共享密钥") != std::string::npos);
    LSX_EXPECT_TRUE(check.hint.find("HRUFT") != std::string::npos);
    receiver.stop();
    LSX_EXPECT_TRUE(!fs::exists(f.inbox));
    LSX_EXPECT_TRUE(!offered && !finished && !applied && !progress && !auth);
}

LSX_TEST(Transfer, ProbeAndRealSendAgreeOnConnectionFailures)
{
    Fixture f;
    TransferManager sender(f.sendDevice, f.options);
    auto verify = [&](const char* stage, const char* code) {
        const auto check = checkConnection(f.recvDevice);
        const auto result = sender.sendClipboard(f.recvDevice, "private text");
        const auto actual = diagnoseTransfer(result);
        LSX_EXPECT_TRUE(!check.ok && !actual.ok);
        LSX_EXPECT_EQ(check.stage, stage);
        LSX_EXPECT_EQ(actual.stage, check.stage);
        LSX_EXPECT_EQ(check.code, code);
        LSX_EXPECT_EQ(actual.code, check.code);
        LSX_EXPECT_TRUE(!actual.hint.empty() && !actual.message.empty());
        LSX_EXPECT_TRUE((actual.hint + actual.message).find("private") == std::string::npos);
    };
    verify("target", "invalid_endpoint"); // port zero
    {
        TransferManager listener(f.recvDevice, f.options);
        listener.listen(f.inbox, true);
        f.recvDevice.tcp_port = listener.port();
    }
    verify("connect", "refused");
}

LSX_TEST(Transfer, ProbeIsNotAuthenticationOrApproval)
{
    Fixture f;
    std::atomic<unsigned> offered{0}, notices{0};
    Diagnostic authNotice;
    TransferCallbacks callbacks;
    callbacks.authFailure = [&](const Diagnostic& d) {
        if (++notices == 1) authNotice = d;
    };
    callbacks.accept = [&](const ReceiveRequest&) { ++offered; return false; };
    TransferManager receiver(f.recvDevice, f.options, callbacks);
    receiver.listen(f.inbox, true);
    f.recvDevice.tcp_port = receiver.port();
    const auto src = f.create("private-file.txt", 7);
    LSX_EXPECT_TRUE(checkConnection(f.recvDevice).ok);
    auto other = f.options;
    other.key = randomBytes(32);
    TransferManager unmatched(f.sendDevice, other);
    auto failure = diagnoseTransfer(unmatched.sendFiles(f.recvDevice, {src}));
    LSX_EXPECT_EQ(failure.stage, "auth");
    LSX_EXPECT_EQ(failure.code, "auth_incomplete");
    LSX_EXPECT_TRUE(failure.hint.find("密钥") != std::string::npos);
    LSX_EXPECT_TRUE((failure.message + failure.hint).find(keyToBase64(other.key)) == std::string::npos);
    LSX_EXPECT_EQ(diagnoseTransfer(unmatched.sendClipboard(f.recvDevice, "private")).code, "auth_incomplete");
    TransferManager sender(f.sendDevice, f.options);
    auto changed = f.recvDevice;
    changed.device_id = randomId();
    failure = diagnoseTransfer(sender.sendFiles(changed, {src}));
    LSX_EXPECT_EQ(failure.code, "identity_mismatch");
    LSX_EXPECT_EQ(offered.load(), 0u);
    failure = diagnoseTransfer(sender.sendFiles(f.recvDevice, {src}));
    LSX_EXPECT_EQ(failure.stage, "offer");
    LSX_EXPECT_EQ(failure.code, "declined");
    LSX_EXPECT_TRUE((failure.message + failure.hint).find("private") == std::string::npos);
    receiver.stop();
    LSX_EXPECT_EQ(offered.load(), 1u);
    LSX_EXPECT_EQ(notices.load(), 1u);
    LSX_EXPECT_EQ(authNotice.code, "auth_failed");
    const auto notice = authNotice.message + authNotice.hint;
    LSX_EXPECT_TRUE(notice.find(keyToBase64(f.options.key)) == std::string::npos);
    LSX_EXPECT_TRUE(notice.find(f.sendDevice.name) == std::string::npos);
    LSX_EXPECT_TRUE(notice.find("private") == std::string::npos);
    LSX_EXPECT_TRUE(!fs::exists(f.inbox));
}

LSX_TEST(Transfer, DiagnoseStorageLocallyAndKeepPeerAdvicePrivate)
{
    Fixture f;
    auto callbacks = acceptEverything();
    Diagnostic received;
    callbacks.finished = [&](const TransferRecord& record) { received = diagnoseTransfer(record); };
    TransferManager receiver(f.recvDevice, f.options, callbacks);
    f.inbox = f.root / "private-name";
    receiver.listen(f.inbox, true);
    f.recvDevice.tcp_port = receiver.port();
    f.create("private-name", 3); // late conflict with intended directory
    TransferManager sender(f.sendDevice, f.options);
    LSX_EXPECT_TRUE(checkConnection(f.recvDevice).ok);
    const auto sent = diagnoseTransfer(sender.sendFiles(f.recvDevice, {f.create("private-data", 100)}));
    receiver.stop();
    LSX_EXPECT_EQ(sent.code, "peer_failed");
    LSX_EXPECT_EQ(received.stage, "storage");
    LSX_EXPECT_EQ(received.code, "storage_failed");
    LSX_EXPECT_TRUE((sent.message + sent.hint + received.message + received.hint)
                        .find("private") == std::string::npos);
    LSX_EXPECT_EQ(fs::file_size(f.inbox), 3u);
}

LSX_TEST(Transfer, DiagnosticsDoNotGuessFromOldErrorText)
{
    TransferRecord saved;
    saved.error = "private: TCP 连接被拒绝 secret.txt";
    saved.status = "failed";
    const auto d = diagnoseTransfer(saved);
    LSX_EXPECT_TRUE(!d.ok);
    LSX_EXPECT_EQ(d.code, "unknown_failure");
    LSX_EXPECT_TRUE((d.message + d.hint).find("private") == std::string::npos);
    saved.status = "committed_unconfirmed";
    LSX_EXPECT_EQ(diagnoseTransfer(saved).code, "committed_unconfirmed");
    saved.status = "unconfirmed";
    LSX_EXPECT_EQ(diagnoseTransfer(saved).code, "unconfirmed");
}


LSX_TEST(Transfer, ClipboardPolicyAfterReachableEndpoint)
{
    Fixture f;
    std::atomic<unsigned> applied{0};
    auto callbacks = acceptEverything();
    callbacks.clipboard = [&](const DeviceInfo&, const std::string&) { ++applied; };
    TransferManager receiver(f.recvDevice, f.options, callbacks);
    receiver.listen(f.inbox, true);
    f.recvDevice.tcp_port = receiver.port();
    LSX_EXPECT_TRUE(checkConnection(f.recvDevice).ok);
    auto plaintext = f.options;
    plaintext.encrypt = false;
    TransferManager first(f.sendDevice, plaintext);
    const auto result = diagnoseTransfer(first.sendClipboard(f.recvDevice, "test"));
    LSX_EXPECT_TRUE(!result.ok);
    LSX_EXPECT_EQ(result.code, "encryption_required");
    LSX_EXPECT_EQ(applied.load(), 0u);
    TransferManager second(f.sendDevice, f.options);
    LSX_EXPECT_TRUE(diagnoseTransfer(second.sendClipboard(f.recvDevice, "test")).ok);
    LSX_EXPECT_EQ(applied.load(), 1u);
}

LSX_TEST(Transfer, WindowedFilePolicyWaitsForAuthenticatedFirstAck)
{
    Fixture f;
    const auto empty = f.create("empty", 0);
    const auto file = f.create("body", 10 * chunkSize + 3);
    auto callbacks = acceptEverything();
    std::atomic<unsigned> rejections{0};
    callbacks.finished = [&](const TransferRecord& r) {
        if (r.diagnostic.code == "encryption_required") ++rejections;
    };
    TransferManager receiver(f.recvDevice, f.options, callbacks);
    receiver.listen(f.inbox);
    f.recvDevice.tcp_port = receiver.port();
    const auto check = [&](FileTransport mode, unsigned window) {
        auto opts = f.options;
        opts.transport = mode;
        opts.tcp_window = window;
        opts.encrypt = false;
        TransferManager sender(f.sendDevice, opts);
        const auto rejected = sender.sendFiles(f.recvDevice, {empty, file});
        LSX_EXPECT_EQ(rejected.diagnostic.code, "encryption_required");
        LSX_EXPECT_TRUE(rejected.error.find("E_ENCRYPTION ") == 0);
        LSX_EXPECT_TRUE(!fs::exists(f.inbox / rejected.transfer_id));
    };
    for (unsigned w : {1u, 4u, 8u}) check(FileTransport::Tcp, w);
#ifdef LSX_TRANSFER_WITH_UDT
    LSX_EXPECT_TRUE(receiver.weakListening());
    check(FileTransport::Hruft, 1);
#endif
    auto secure = f.options;
    secure.tcp_window = 8;
    TransferManager sender(f.sendDevice, secure);
    const auto sent = sender.sendFiles(f.recvDevice, {empty, file});
    receiver.stop();
    LSX_EXPECT_EQ(rejections.load(), hruftAvailable() ? 4u : 3u);
    LSX_EXPECT_EQ(sent.status, "ok");
    LSX_EXPECT_EQ(sha256File(f.result(file)), sha256File(file));
}

LSX_TEST(Transfer, LocalOpenFailureIsStorageNotTransport)
{
    Fixture f;
    const auto file = f.create("private.bin", 128);
    auto callbacks = acceptEverything();
    TransferRecord received;
    callbacks.progress = [&](const TransferRecord& r, std::uint64_t n) {
        if (n) return;
        // The prepared placeholder is a file. A later local directory conflict
        // (not an I/O error on the wire) should be reported on this machine.
        const auto p = f.inbox / (".partial-" + r.transfer_id) / file.filename();
        fs::rename(p, f.root / "placeholder");
        fs::create_directory(p);
    };
    callbacks.finished = [&](const TransferRecord& r) { received = r; };
    TransferManager receiver(f.recvDevice, f.options, callbacks);
    receiver.listen(f.inbox);
    f.recvDevice.tcp_port = receiver.port();
    TransferManager sender(f.sendDevice, f.options);
    auto result = sender.sendFiles(f.recvDevice, {file});
    receiver.stop();
    LSX_EXPECT_TRUE(result.status != "ok");
    LSX_EXPECT_EQ(received.error, "无法打开接收文件");
    LSX_EXPECT_EQ(received.diagnostic.stage, "storage");
    LSX_EXPECT_EQ(received.diagnostic.code, "file_io_failed");
    LSX_EXPECT_TRUE(!fs::exists(f.inbox / result.transfer_id));
    LSX_EXPECT_TRUE((received.diagnostic.hint + received.diagnostic.message + result.error)
        .find("private.bin") == std::string::npos);
}

LSX_TEST(Transfer, MissingPublishedMemberIsNotAResumableStage)
{
    Fixture f;
    const auto file = f.create("local.txt", 512);
    auto callbacks = acceptEverything();
    TransferRecord received;
    callbacks.finished = [&](const TransferRecord& r) { received = r; };
    TransferManager receiver(f.recvDevice, f.options, callbacks);
    receiver.listen(f.inbox);
    f.recvDevice.tcp_port = receiver.port();
    TransferManager sender(f.sendDevice, f.options);
    const auto sent = sender.sendFiles(f.recvDevice, {file});
    receiver.stop();
    LSX_EXPECT_EQ(sent.status, "ok");
    const auto target = f.inbox / sent.transfer_id / file.filename();
    const auto backup = f.root / "backup";
    fs::rename(target, backup);
    receiver.listen(f.inbox);
    const auto repeated = sender.sendFiles(f.recvDevice, {file});
    receiver.stop();
    LSX_EXPECT_EQ(repeated.status, "failed");
    LSX_EXPECT_EQ(received.status, "failed");
    LSX_EXPECT_EQ(received.diagnostic.code, "published_conflict");
    LSX_EXPECT_EQ(received.diagnostic.stage, "storage");
    LSX_EXPECT_TRUE(!fs::exists(target));
    LSX_EXPECT_TRUE(!fs::exists(f.inbox / (".partial-" + sent.transfer_id)));
    LSX_EXPECT_EQ(sha256File(file), sha256File(backup));
    const auto clean = f.root / "new-inbox";
    receiver.listen(clean);
    f.recvDevice.tcp_port = receiver.port();
    LSX_EXPECT_EQ(sender.sendFiles(f.recvDevice, {file}).status, "ok");
    receiver.stop();
    LSX_EXPECT_EQ(sha256File(file), sha256File(clean / sent.transfer_id / file.filename()));
}
