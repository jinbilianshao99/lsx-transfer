#pragma once
#include "core/Transfer.h"

namespace lsx::transfer {

class History {
public:
    explicit History(const std::filesystem::path& path);
    // 创建时固定相对路径的基准。首次打开或重试留在调用 add/list 的后台线程。
    // list(0) 直接返回空列表，不触发打开或建表。
    static std::shared_ptr<History> lazy(const std::filesystem::path& path);
    ~History();

    // 仅存摘要，不额外保存文件展示名、完整路径或剪贴板内容。
    // list() 返回的 display_name 为空；错误文本仍按传输层提供的内容保存。
    void add(const TransferRecord& record);
    std::vector<TransferRecord> list(unsigned limit = 100) const;

private:
    struct Deferred {};
    History(const std::filesystem::path& path, Deferred);
    struct Db;
    std::unique_ptr<Db> db_;
};

} // namespace lsx::transfer
