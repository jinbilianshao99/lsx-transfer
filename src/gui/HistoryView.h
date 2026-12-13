#pragma once

#include "core/History.h"

#include <QTableWidget>

class HistoryView : public QTableWidget {
public:
    explicit HistoryView(QWidget* parent = nullptr);
    void updateHistory(const std::vector<lsx::transfer::TransferRecord>& records);
};
