#include "gui/DeviceListWidget.h"
#include "DiscoveryRole.h"

#include <QPainter>
#include <QStyledItemDelegate>
#include <memory>

using namespace lsx::transfer;

namespace {
constexpr int directRole = Qt::UserRole + 1;

class DeviceDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const auto rect = option.rect.adjusted(1, 2, -1, -2);
        const bool selected = option.state & QStyle::State_Selected;
        if (selected || (option.state & QStyle::State_MouseOver)) {
            painter->setBrush(selected ? QColor("#e9f2ff") : QColor("#f4f8fd"));
            painter->setPen(selected ? QColor("#b8d3f7") : QColor("#eef3f9"));
            painter->drawRoundedRect(rect, 10, 10);
        }
        const bool direct = index.data(directRole).toBool();
        const auto x = rect.left() + 13;
        painter->setPen(Qt::NoPen);
        painter->setBrush(direct ? QColor("#3978cb") : QColor("#1e9b71"));
        painter->drawEllipse(QPoint(x + 4, rect.center().y()), 4, 4);
        const auto lines = index.data(Qt::DisplayRole).toString().split('\n');
        auto font = option.font;
        font.setWeight(QFont::DemiBold);
        painter->setFont(font);
        painter->setPen(QColor("#173655"));
        const auto titleRect = rect.adjusted(32, 6, -9, -rect.height() / 2);
        painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter,
            painter->fontMetrics().elidedText(lines.value(0), Qt::ElideRight, titleRect.width()));
        painter->setFont(option.font);
        painter->setPen(QColor("#526983"));
        const auto addressRect = rect.adjusted(32, rect.height() / 2, -9, -5);
        painter->drawText(addressRect, Qt::AlignLeft | Qt::AlignVCenter,
            painter->fontMetrics().elidedText(lines.value(1), Qt::ElideRight, addressRect.width()));
        painter->restore();
    }
};
}

DeviceListWidget::DeviceListWidget(QWidget* parent) : QListWidget(parent)
{
    setObjectName("deviceList");
    setAccessibleName(tr("局域网设备"));
    setSelectionMode(SingleSelection);
    setItemDelegate(new DeviceDelegate(this));
    setMouseTracking(true);
    setSpacing(2);
}

void DeviceListWidget::found(const DeviceInfo& device)
{
    if (isDiscoveryProbe(device.device_id)) return; // Never replace a manual target with a probe.
    // 手动添加的同一端点改用已发现身份，并保留当前选择。
    const auto manual = "direct:" + device.ip + ":" + std::to_string(device.tcp_port);
    const auto prior = devices_.find(manual);
    bool restoreSelection = false;
    if (prior != devices_.end()) {
        restoreSelection = prior->second.item->isSelected();
        std::unique_ptr<QListWidgetItem> item(takeItem(row(prior->second.item)));
        devices_.erase(prior);
    }
    const auto key = "announced:" + device.device_id;
    upsert(key, device, false);
    if (restoreSelection) setCurrentItem(devices_.at(key).item);
}

void DeviceListWidget::addDirect(const DeviceInfo& device)
{
    for (const auto& [key, entry] : devices_) {
        if (entry.device.ip == device.ip && entry.device.tcp_port == device.tcp_port) {
            setCurrentItem(entry.item);
            return;
        }
    }
    const auto key = "direct:" + device.ip + ":" + std::to_string(device.tcp_port);
    upsert(key, device, true);
    setCurrentItem(devices_.at(key).item);
}

void DeviceListWidget::upsert(const std::string& key, const DeviceInfo& device, bool direct)
{
    auto found = devices_.find(key);
    if (found == devices_.end()) {
        auto row = std::make_unique<QListWidgetItem>();
        row->setData(Qt::UserRole, QString::fromStdString(key));
        row->setData(directRole, direct);
        row->setSizeHint(QSize(170, 56));
        found = devices_.emplace(key, Entry{device, row.get(), direct}).first;
        addItem(row.release());
    }
    found->second.device = device;
    const auto address = QString("%1:%2").arg(QString::fromStdString(device.ip)).arg(device.tcp_port);
    const auto label = QString("%1\n%2").arg(QString::fromStdString(device.name), address);
    auto* item = found->second.item;
    if (item->text() != label) {
        item->setText(label);
        item->setToolTip(label);
    }
}

void DeviceListWidget::removeExpired()
{
    const auto cutoff = nowMs() - 8500;
    for (auto entry = devices_.begin(); entry != devices_.end();) {
        if (entry->second.direct || entry->second.device.last_seen_ms >= cutoff) {
            ++entry;
            continue;
        }
        // In SingleSelection mode removing the current row can silently select
        // its neighbour. Never retarget a subsequent send without a user click.
        if (entry->second.item == currentItem()) setCurrentRow(-1);
        std::unique_ptr<QListWidgetItem> item(takeItem(row(entry->second.item)));
        entry = devices_.erase(entry);
    }
}

void DeviceListWidget::clearDevices()
{
    devices_.clear();
    clear();
}

std::optional<DeviceInfo> DeviceListWidget::selectedDevice() const
{
    if (const auto* item = currentItem(); item && item->isSelected()) {
        const auto found = devices_.find(item->data(Qt::UserRole).toString().toStdString());
        if (found != devices_.end()) return found->second.device;
    }
    return std::nullopt;
}
