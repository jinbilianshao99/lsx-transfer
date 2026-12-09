#include "gui/TransferPanel.h"

#include <QHeaderView>
#include <QProgressBar>

#include <algorithm>

using namespace lsx::transfer;

TransferPanel::TransferPanel(QWidget* parent) : QTableWidget(0, 4, parent)
{
    setObjectName("transferPanel");
    setAccessibleName(tr("传输队列"));
    setHorizontalHeaderLabels({tr("设备"), tr("内容"), tr("进度"), tr("状态")});
    horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    verticalHeader()->hide();
    verticalHeader()->setDefaultSectionSize(36);
    setEditTriggers(NoEditTriggers);
    setSelectionBehavior(SelectRows);
    setAlternatingRowColors(true);
}

TransferPanel::Row& TransferPanel::rowFor(const TransferRecord& record)
{
    auto existing = rows_.find(record.id);
    if (existing != rows_.end()) return existing->second;
    insertRow(0);
    const auto direction = record.direction == "send" ? tr("发送") : tr("接收");
    auto device = std::make_unique<QTableWidgetItem>(
        tr("%1 · %2").arg(direction, QString::fromStdString(record.peer_name)));
    setItem(0, 0, device.release());
    auto name = QString::fromStdString(record.display_name);
    if (record.file_count > 1) name = tr("%1 等 %2 个文件").arg(name).arg(record.file_count);
    if (name.isEmpty()) name = record.file_count ? tr("文件") : tr("剪贴板");
    auto content = std::make_unique<QTableWidgetItem>(name);
    content->setToolTip(name);
    setItem(0, 1, content.release());
    auto* progress = new QProgressBar(this);
    progress->setRange(0, 100);
    progress->setValue(0);
    setCellWidget(0, 2, progress);
    auto status = std::make_unique<QTableWidgetItem>(tr("传输中"));
    auto result = rows_.emplace(record.id, Row{status.get(), progress}).first;
    setItem(0, 3, status.release());
    return result->second;
}

void TransferPanel::updateTransfer(const TransferRecord& record, std::uint64_t bytes)
{
    auto& row = rowFor(record);
    if (record.total_bytes) {
        const auto percentage = std::min(100.0L, 100.0L * bytes / record.total_bytes);
        row.progress->setValue(static_cast<int>(percentage));
    }
}

void TransferPanel::complete(const TransferRecord& record)
{
    auto& row = rowFor(record);
    if (record.status == "ok") row.progress->setValue(100);
    row.status->setText(record.status == "ok" ? tr("已完成") :
                        record.status == "partial" ? tr("已中断") : tr("失败"));
    row.status->setToolTip(QString::fromStdString(record.error));
}
