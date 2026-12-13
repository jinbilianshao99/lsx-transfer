#pragma once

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
