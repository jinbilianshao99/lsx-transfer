#pragma once

#include "core/Transfer.h"

#include <QTableWidget>
#include <deque>
#include <map>

class QProgressBar;

class TransferPanel : public QTableWidget {
public:
    explicit TransferPanel(QWidget* parent = nullptr);
    void updateTransfer(const lsx::transfer::TransferRecord& record, std::uint64_t bytes);
    static constexpr std::size_t completedLimit = 100;
    void discardIncomplete();
    void complete(const lsx::transfer::TransferRecord& record);

private:
    struct Row { QTableWidgetItem* status; QProgressBar* progress; bool complete = false; };
    Row& rowFor(const lsx::transfer::TransferRecord& record);
    std::map<std::string, Row> rows_;
    std::deque<std::string> completed_;
};
