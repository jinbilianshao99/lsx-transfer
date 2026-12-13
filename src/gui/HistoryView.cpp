#include "gui/HistoryView.h"
#include "gui/TransferStatus.h"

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

void HistoryView::updateHistory(const std::vector<TransferRecord>& records)
{
    if (static_cast<int>(records.size()) != rowCount()) setRowCount(static_cast<int>(records.size()));
    const QLocale locale;
    int row = 0;
    for (const auto& record : records) {
        const QStringList columns{
            QDateTime::fromMSecsSinceEpoch(record.started_at).toString("yyyy-MM-dd HH:mm"),
            record.direction == "send" ? tr("发送") : tr("接收"),
            QString::fromStdString(record.peer_name),
            locale.formattedDataSize(static_cast<qint64>(record.total_bytes)),
            transferStatus(record.status)};
        for (int column = 0; column < columns.size(); ++column) {
            auto* cell = item(row, column);
            if (!cell) {
                cell = new QTableWidgetItem(columns[column]);
                setItem(row, column, cell);
            } else if (cell->text() != columns[column]) {
                cell->setText(columns[column]);
            }
            if (column == 4) {
                const auto error = QString::fromStdString(record.error);
                if (cell->toolTip() != error) cell->setToolTip(error);
            }
        }
        ++row;
    }
}
