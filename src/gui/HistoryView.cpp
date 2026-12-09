#include "gui/HistoryView.h"

#include <QDateTime>
#include <QHeaderView>
#include <QLocale>

using namespace lsx::transfer;

HistoryView::HistoryView(QWidget* parent) : QTableWidget(0, 5, parent)
{
    setObjectName("historyView");
    setAccessibleName(tr("传输历史"));
    setHorizontalHeaderLabels({tr("时间"), tr("方向"), tr("设备"), tr("大小"), tr("状态")});
    horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    setSelectionBehavior(SelectRows);
    setEditTriggers(NoEditTriggers);
    setAlternatingRowColors(true);
    verticalHeader()->hide();
}

void HistoryView::updateHistory(const History& history)
{
    const auto records = history.list();
    setRowCount(static_cast<int>(records.size()));
    int row = 0;
    for (const auto& record : records) {
        const QStringList columns{
            QDateTime::fromMSecsSinceEpoch(record.started_at).toString("yyyy-MM-dd HH:mm"),
            record.direction == "send" ? tr("发送") : tr("接收"),
            QString::fromStdString(record.peer_name),
            QLocale().formattedDataSize(static_cast<qint64>(record.total_bytes)),
            record.status == "ok" ? tr("已完成") : record.status == "partial" ? tr("已中断") : tr("失败")};
        for (int column = 0; column < columns.size(); ++column) {
            auto item = std::make_unique<QTableWidgetItem>(columns[column]);
            if (column == 4) item->setToolTip(QString::fromStdString(record.error));
            setItem(row, column, item.release());
        }
        ++row;
    }
}
