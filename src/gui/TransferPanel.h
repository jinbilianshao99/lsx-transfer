#pragma once

#include "core/Transfer.h"

#include <QTableWidget>
#include <map>

class QProgressBar;

class TransferPanel : public QTableWidget {
public:
    explicit TransferPanel(QWidget* parent = nullptr);
    void updateTransfer(const lsx::transfer::TransferRecord& record, std::uint64_t bytes);
    void complete(const lsx::transfer::TransferRecord& record);

private:
    struct Row { QTableWidgetItem* status; QProgressBar* progress; };
    Row& rowFor(const lsx::transfer::TransferRecord& record);
    std::map<std::string, Row> rows_;
};
