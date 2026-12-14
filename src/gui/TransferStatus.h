#pragma once

#include "core/Discovery.h"
#include "core/Transfer.h"
#include "gui/DiagnosticDialog.h"
#include <QObject>
#include <string>

inline QString transferStatus(const std::string& status)
{
    if (status == "ok") return QObject::tr("已完成");
    if (status == "partial") return QObject::tr("已中断");
    if (status == "unconfirmed") return QObject::tr("对端结果未确认");
    if (status == "committed_unconfirmed") return QObject::tr("已接收，回执未送达");
    return QObject::tr("失败");
}

inline QString transferReport(const lsx::transfer::TransferRecord& record,
                              const lsx::transfer::Diagnostic& result)
{
    const auto direction = record.direction == "send" ? QObject::tr("发送") : QObject::tr("接收");
    auto peer = QObject::tr("地址未确认");
    if (lsx::transfer::Discovery::isPeerAddress(record.peer_ip)) {
        peer = QString::fromStdString(record.peer_ip);
        if (record.direction == "send" && record.target_port) {
            const auto mode = record.transport == lsx::transfer::FileTransport::Hruft
                ? QStringLiteral("HRUFT/UDP") : QStringLiteral("TCP");
            peer = QStringLiteral("%1 %2:%3").arg(mode, peer, QString::number(record.target_port));
        }
    }
    return QObject::tr("%1 · %2 · %3\n%4")
        .arg(direction, peer, transferStatus(record.status), diagnosticText(result));
}

inline QString transferNotification(const lsx::transfer::TransferRecord& record, const QString& dbError)
{
    QString result;
    if (record.status == "committed_unconfirmed")
        result = QObject::tr("已接收，回执未送达。请告知对端，避免重复发送。");
    else if (record.status == "unconfirmed")
        result = QObject::tr("对端结果未确认，请核实接收情况后再重试。");
    else if (record.status != "ok")
        result = QObject::tr("传输未完成 · %1（到传输队列查看诊断）")
            .arg(QString::fromStdString(record.diagnostic.message.empty()
                ? record.error : record.diagnostic.message));
    else
        result = QObject::tr("传输完成 · %1").arg(QString::fromStdString(record.peer_name));
    if (!dbError.isEmpty()) result += QObject::tr("；历史记录写入失败 · %1").arg(dbError);
    return result;
}
