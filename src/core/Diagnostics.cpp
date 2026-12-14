#include "core/DiagnosticDetail.h"

#include "core/Crypto.h"
#include "core/Discovery.h"
#include "core/TcpSocket.h"

#include <string_view>

namespace lsx::transfer {
namespace {
using detail::TcpError;
using detail::TcpFault;

Diagnostic invalidTarget()
{
    return {false, "target", "invalid_endpoint", "目标地址或端口无效",
            "选择接收端的 IPv4 和实际监听端口（1–65535），不要填写组播或广播地址。"};
}

Diagnostic connectFailure(const TcpError* error)
{
    const auto fault = error ? error->fault : TcpFault::Other;
    if (fault == TcpFault::Refused)
        return {false, "connect", "refused", "TCP 连接被拒绝",
                "确认接收端已启动且监听成功，核对目标 IP 和端口；检查是否仅限本机或有拒绝规则。"};
    if (fault == TcpFault::Unreachable)
        return {false, "connect", "unreachable", "系统报告目标网络或主机不可达",
                "核对接收端当前网卡的 IPv4，确认两端网络可互访，检查路由、VPN 和无线客户端隔离。"};
    if (fault == TcpFault::Timeout)
        return {false, "connect", "timeout", "TCP 连接超时",
                "确认设备在线、地址未变化，检查网络隔离及接收端对该 TCP 端口的入站规则。超时不能确定是防火墙。"};
    return {false, "connect", "connect_failed", "未能建立 TCP 连接",
            "确认接收端的监听状态、网卡、IPv4 和 TCP 端口；检查本机网络权限后重试。"};
}

Diagnostic handshakeFailure(const TcpError* error)
{
    if (error && error->fault == TcpFault::Timeout)
        return {false, "handshake", "timeout", "TCP 已连接，握手响应超时",
                "确认是 lsx-transfer 传输端口；接收端可能忙，请等待已有任务完成后再试。"};
    if (error && error->fault == TcpFault::Closed)
        return {false, "handshake", "handshake_closed", "TCP 已连接，对端在握手时断开",
                "核对接收服务、程序版本与监听端口，再检查接收端日志。本阶段尚未验证共享密钥。"};
    return {false, "handshake", "handshake_invalid", "TCP 已连接，未取得有效的 lsx-transfer 握手响应",
            "核对接收端应用、版本和传输端口。端口可连不代表配对成功。"};
}

Diagnostic cancelled(const char* stage)
{
    return {false, stage, "cancelled", "操作已取消", "如需继续，请重新选择目标并手动重试。"};
}

Diagnostic unconfirmed(bool receiver)
{
    return receiver
        ? Diagnostic{false, "commit", "committed_unconfirmed", "本机已完成接收，但最终确认未能发出",
                     "先核对接收内容并告知发送方，不要盲目重发。"}
        : Diagnostic{false, "commit", "unconfirmed", "已发出提交请求，未收到最终确认",
                     "对方可能已接收。先在接收端核对文件或剪贴板内容，不要盲目重发。"};
}
} // namespace

Diagnostic checkConnection(const DeviceInfo& peer, const std::atomic<bool>* cancel)
{
    // Stop before the authenticated identity frame. Even an older receiver
    // only creates history / prompts after verifying that frame.
    const char* stage = "connect";
    try {
        if (!peer.tcp_port || !Discovery::isPeerAddress(peer.ip)) return invalidTarget();
        auto socket = TcpSocket::connectTo(peer, cancel);
        stage = "handshake";
        const auto until = std::chrono::steady_clock::now() + detail::handshakeTimeout;
        socket.writeUntil(encodeFrame(MsgType::Hello, randomBytes(detail::nonceSize)), cancel, until);
        MsgType type{};
        std::uint32_t size = 0;
        if (!decodeHeader(socket.readUntil(frameHeaderSize, cancel, until), type, size) ||
            type != MsgType::Challenge || size != detail::nonceSize)
            return handshakeFailure(nullptr);
        socket.readUntil(detail::nonceSize, cancel, until);
        return {true, "handshake", "challenge_ok", "TCP 已连接，收到 lsx-transfer 握手响应",
                "尚未验证设备身份、共享密钥、接收权限、写入或 HRUFT/UDP。先用 TCP 发送一个小文件确认。"};
    } catch (const std::exception& error) {
        if (cancel && *cancel) return cancelled(stage);
        const auto* tcp = dynamic_cast<const TcpError*>(&error);
        return std::string_view(stage) == "connect" ? connectFailure(tcp) : handshakeFailure(tcp);
    }
}

Diagnostic diagnoseTransfer(const TransferRecord& record)
{
    if (record.status == "ok")
        return {true, "commit", "ok", "传输已完成", "可在接收端核对内容。"};
    if (record.status == "unconfirmed") return unconfirmed(false);
    if (record.status == "committed_unconfirmed") return unconfirmed(true);
    if (!record.diagnostic.code.empty()) return record.diagnostic;
    return {false, "unknown", "unknown_failure", "没有可用的失败阶段信息",
            "请查看两端本次任务提示，核对接收端是否已收到内容。"};
}

Diagnostic detail::FailureContext::describe(const TransferRecord& record,
                                            const std::exception& error) const
{
    // Final-confirmation uncertainty takes precedence even over cancellation.
    if (record.status == "unconfirmed" || record.status == "committed_unconfirmed")
        return diagnoseTransfer(record);
    const std::string_view where(stage);
    const std::string_view what(error.what());
    const bool receiver = record.direction == "recv";
    const auto* tcp = dynamic_cast<const TcpError*>(&error);
    if (dynamic_cast<const PeerRejected*>(&error)) {
        // Only sealed public error codes are meaningful. No relaying arbitrary
        // text as advice, even if the peer is an authenticated older version.
        if (what == "E_DECLINED 接收方拒绝请求")
            return {false, "offer", "declined", "接收端未同意请求",
                    "请对方查看接收提示并及时确认；命令行监听还需明确允许接收。"};
        if (what == "E_CANCELLED 接收方已取消传输")
            return {false, stage, "peer_cancelled", "接收端取消了本次传输", "请与对方确认后再重试。"};
        if (what == "E_ENCRYPTION 接收方要求加密，请在两端启用加密")
            return {false, stage, "encryption_required", "接收端要求加密", "请在两端启用加密后再发送。"};
        if (where == "commit" && !record.clipboard)
            return {false, stage, "peer_failed", "接收端未能提交本批文件",
                    "请在接收端核对本批文件是否已存在、被改动或缺失，以及写入权限。先备份核对，不要盲目续传。"};
        return {false, stage, "peer_failed", "接收端报告处理失败",
                record.clipboard ? "查看接收端剪贴板或输出错误，核对其是否允许接收文本。"
                                 : "查看接收端错误，核对接收目录、写入权限、可用空间及同批次冲突。"};
    }
    if (what == "传输已取消") return cancelled(stage);
    if (where == "target") return invalidTarget();
    if (where == "connect") {
        if (!hruft) return connectFailure(tcp);
        return {false, stage, "hruft_connect_failed", "未能建立 HRUFT 连接",
                "先切换 TCP 发送小文件。再确认两端支持 HRUFT、接收端已监听同号 UDP 端口且允许入站。"};
    }
    if (where == "handshake") {
        if (!hruft) return handshakeFailure(tcp);
        return {false, stage, "hruft_handshake_failed", "HRUFT 握手未完成",
                "核对两端版本和 UDP 端口，切换 TCP 复测。TCP 测试不验证 HRUFT。"};
    }
    if (where == "auth") {
        if (what == "对端身份与所选设备不匹配")
            return {false, stage, "identity_mismatch", "未能核对所选设备的身份",
                    "请在对方确认 IP 和设备名称后刷新设备列表，不要向不相符的设备发送。"};
        return {false, stage, "auth_incomplete", "未完成共享密钥与设备身份验证",
                "私下核对两端共享密钥及版本，查看接收端日志。密钥不同、连接中断等均可能导致此结果。"};
    }
    if (where == "prepare") {
        if (what == "当前版本未包含 HRUFT 弱网传输" || (hruft && what == "UDP 45678 用于设备发现，请改用 TCP 或指定其他传输端口"))
            return {false, stage, "hruft_unavailable", "当前配置无法使用 HRUFT",
                    "先切换 TCP；确认两端均包含 HRUFT，且传输端口未占用设备发现的 UDP 45678。"};
        return {false, stage, "prepare_failed", "发送前准备失败",
                record.clipboard ? "检查设备配置及剪贴板文本大小（不超过 256 KiB）。"
                                 : "核对本机配置、源文件是否可读、文件名是否重名或不支持。尚未连接对方。"};
    }
    if (what == "接收方拒绝文件" || what == "接收方拒绝剪贴板")
        return {false, stage, "declined", "本机未同意接收", "核对接收选项或确认窗口是否超时。"};
    if (what == "对端未启用加密")
        return {false, stage, "encryption_required", "发送端未启用所需的加密", "请在两端启用加密后再发送。"};
    if (receiver && dynamic_cast<const PublishedConflict*>(&error))
        return {false, "storage", "published_conflict", "已接收批次的文件内容不同、缺失或路径已改变",
                "本次未覆盖已有文件，不能直接续传。请先备份并核对已有批次，改用新的空目录接收。"};
    if (receiver && dynamic_cast<const ReceiveFileError*>(&error))
        return {false, "storage", "file_io_failed", "本机无法创建、写入或关闭接收文件",
                "检查接收目录、写入权限、可用空间和单文件大小限制；保留已接收内容，排除故障后重试。"};
    if (where == "storage")
        return {false, stage, "storage_failed", "接收目录或暂存文件准备失败",
                "确认接收路径是可写目录，有足够空间且未被同一批次占用。不要直接删除已有文件。"};
    if (where == "offer")
        return {false, stage, "offer_failed", "接收请求或应答未完成",
                "检查对方是否仍在监听、是否收到接收提示，查看接收端日志。"};
    if (where == "commit")
        return {false, stage, "commit_failed", "未完成校验或提交",
                receiver ? "检查已有同名内容、磁盘空间和写入权限，保留原件并核对两端记录。"
                         : "请先在接收端核对本批次是否已保存，再决定是否重试。"};
    if (what.find("源文件已改变") == 0)
        return {false, stage, "source_changed", "发送过程中源文件已改变", "请等待文件停止写入后重新选择并发送。"};
    if (record.clipboard && receiver)
        return {false, stage, "clipboard_failed", "本机未能应用剪贴板内容",
                "确认本机剪贴板或标准输出可写、文本编码正确，先核对内容再重试。"};
    if (!receiver && !record.clipboard)
        return {false, stage, "transfer_failed", "数据传输未完成",
                hruft ? "核对两端加密设置、源文件与接收目录及 UDP 连通性，必要时切换 TCP 重试。"
                      : "核对两端加密设置、源文件、接收端空间和写入权限，检查连接是否中断。"};
    return {false, stage, "transfer_failed", "数据传输未完成",
            hruft ? "核对源文件与接收目录、两端 UDP 连通性，必要时切换 TCP 重试。"
                  : "核对源文件是否仍可读、接收端空间和写入权限及连接是否中断。"};
}
} // namespace lsx::transfer
