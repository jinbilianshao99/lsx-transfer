#pragma once

#include <QString>
#include <optional>

class QWidget;

namespace lsx::transfer {

std::optional<QString> readSystemClipboard(QWidget& owner);
bool writeSystemClipboard(QWidget& owner, const QString& text);

} // namespace lsx::transfer
