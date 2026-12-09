#pragma once
#include "core/Transfer.h"

namespace lsx::transfer {

class History {
public:
    explicit History(const std::filesystem::path& path);
    ~History();
    void add(const TransferRecord& record);
    std::vector<TransferRecord> list(unsigned limit = 100) const;

private:
    struct Db;
    std::unique_ptr<Db> db_;
};

} // namespace lsx::transfer
