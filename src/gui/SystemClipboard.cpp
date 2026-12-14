#include "gui/SystemClipboard.h"

#include <QApplication>
#include <QClipboard>
#include <QMimeData>
#include <QWidget>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <chrono>
#include <thread>
#endif

namespace lsx::transfer {

#ifdef _WIN32
namespace {
class OpenClipboardGuard {
public:
    explicit OpenClipboardGuard(QWidget& owner)
    {
        for (int attempt = 0; attempt < 4; ++attempt) {
            if (::OpenClipboard(reinterpret_cast<HWND>(owner.winId()))) {
                open_ = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
    }

    ~OpenClipboardGuard() { if (open_) ::CloseClipboard(); }
    explicit operator bool() const { return open_; }

private:
    bool open_ = false;
};
}
#endif

std::optional<QString> readSystemClipboard(QWidget& owner)
{
#ifdef _WIN32
    OpenClipboardGuard clipboard(owner);
    if (!clipboard) return std::nullopt;
    const auto handle = GetClipboardData(CF_UNICODETEXT);
    if (!handle) return std::nullopt;
    const auto length = GlobalSize(handle) / sizeof(wchar_t);
    const auto* data = static_cast<const wchar_t*>(GlobalLock(handle));
    if (!data) return std::nullopt;
    const auto* end = std::find(data, data + length, L'\0');
    const auto text = QString::fromWCharArray(data, end - data);
    GlobalUnlock(handle);
    return QString(text).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
#else
    (void)owner;
    const auto* mime = QApplication::clipboard()->mimeData();
    if (!mime || !mime->hasText()) return std::nullopt;
    return mime->text();
#endif
}

bool writeSystemClipboard(QWidget& owner, const QString& text)
{
#ifdef _WIN32
    // CF_UNICODETEXT ends at the first NUL. Fail before clearing the old clipboard.
    if (text.contains(QChar::Null)) return false;
    // 使用 Win32 的 HGLOBAL 转移文本所有权，避免在不同 CRT 的堆之间传递文本缓冲区。
    const auto size = (static_cast<std::size_t>(text.size()) + 1) * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size);
    if (!memory) return false;
    auto* destination = GlobalLock(memory);
    if (!destination) {
        GlobalFree(memory);
        return false;
    }
    std::memcpy(destination, text.utf16(), size - sizeof(wchar_t));
    GlobalUnlock(memory);
    OpenClipboardGuard clipboard(owner);
    if (!clipboard || !EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT, memory)) {
        GlobalFree(memory);
        return false;
    }
    return true;
#else
    (void)owner;
    QApplication::clipboard()->setText(text);
    return true;
#endif
}

} // namespace lsx::transfer
