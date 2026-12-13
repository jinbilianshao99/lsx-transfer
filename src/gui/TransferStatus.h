#pragma once

#include "core/Transfer.h"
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

inline QString transferNotification(const lsx::transfer::TransferRecord& record, const QString& dbError)
{
    QString result;
    if (record.status == "committed_unconfirmed")
        result = QObject::tr("已接收，回执未送达。请告知对端，避免重复发送。");
    else if (record.status == "unconfirmed")
        result = QObject::tr("对端结果未确认，请核实接收情况后再重试。");
    else if (record.status != "ok")
        result = QObject::tr("传输未完成 · %1").arg(QString::fromStdString(record.error));
    else
        result = QObject::tr("传输完成 · %1").arg(QString::fromStdString(record.peer_name));
    if (!dbError.isEmpty()) result += QObject::tr("；历史记录写入失败 · %1").arg(dbError);
    return result;
}
