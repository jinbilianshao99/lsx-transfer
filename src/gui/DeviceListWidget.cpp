#include "gui/DeviceListWidget.h"
#include "DiscoveryRole.h"

#include <QPainter>
#include <QStyledItemDelegate>
#include <memory>

using namespace lsx::transfer;

namespace {
constexpr int directRole = Qt::UserRole + 1;

std::string directKey(const DeviceInfo& device)
{
    return "direct:" + device.ip + ":" + std::to_string(device.tcp_port);
}

bool sameEndpoint(const DeviceInfo& a, const DeviceInfo& b)
{
    return a.ip == b.ip && a.tcp_port == b.tcp_port;
}

std::string keyOf(const QListWidgetItem* item)
{
    return item->data(Qt::UserRole).toByteArray().toStdString();
}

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
    if (device.device_id.empty() || isDiscoveryProbe(device.device_id)) return;
    const auto manual = directKey(device);
    if (const auto prior = devices_.find(manual); prior != devices_.end()) {
        // A direct address can learn its first ID. A later ID may never silently replace it.
        const auto& id = prior->second.device.device_id;
        if (id.empty() || id == device.device_id) {
            upsert(manual, device, true);
            return;
        }
    }
    // Keep every endpoint independent: refreshing another NIC or port cannot retarget a send.
    const auto key = "announced:" + manual + ":" + device.device_id;
    const bool isNew = devices_.find(key) == devices_.end();
    auto& entry = upsert(key, device, false);
    if (!isNew) return;
    for (auto& pair : devices_) {
        auto& other = pair.second;
        if (!sameEndpoint(other.device, device) || other.device.device_id == device.device_id) continue;
        // A conflict remains blocked even when one announcement expires. An existing
        // selection alone is not permission to adopt an identity from discovery.
        other.blocked = entry.blocked = true;
        display(other);
    }
    if (entry.blocked) display(entry);
}

bool DeviceListWidget::addDirect(const DeviceInfo& device)
{
    Entry* candidate = nullptr;
    for (auto& pair : devices_) {
        auto& entry = pair.second;
        if (!sameEndpoint(entry.device, device)) continue;
        if (entry.blocked || candidate) return false;
        if (!device.device_id.empty() && !entry.device.device_id.empty() &&
            entry.device.device_id != device.device_id) return false;
        candidate = &entry;
    }
    if (!candidate) candidate = &upsert(directKey(device), device, true);
    pin(*candidate);
    return true;
}

void DeviceListWidget::pin(Entry& entry)
{
    if (!entry.direct) {
        auto node = devices_.extract(keyOf(entry.item));
        node.key() = directKey(node.mapped().device);
        node.mapped().direct = true;
        node.mapped().item->setData(Qt::UserRole, QByteArray::fromStdString(node.key()));
        node.mapped().item->setData(directRole, true);
        devices_.insert(std::move(node));
    }
    entry.blocked = false;
    display(entry);
    setCurrentItem(entry.item);
}

bool DeviceListWidget::confirmIdentity(const DeviceInfo& expected)
{
    auto* item = currentItem();
    if (!item || !item->isSelected()) return false;
    auto selected = devices_.find(keyOf(item));
    if (selected == devices_.end() || !selected->second.blocked) return false;
    auto& entry = selected->second;
    const auto& target = entry.device;
    if (!sameEndpoint(target, expected) || target.device_id != expected.device_id ||
        target.name != expected.name || target.device_id.empty()) return false;
    if (!entry.direct) {
        auto prior = devices_.find(directKey(target));
        if (prior != devices_.end()) removeEntry(prior);
    }
    pin(entry);
    return true;
}

void DeviceListWidget::removeDirect()
{
    if (currentIsDirect()) removeEntry(devices_.find(keyOf(currentItem())));
}

DeviceListWidget::Entry& DeviceListWidget::upsert(const std::string& key, const DeviceInfo& device, bool direct)
{
    auto found = devices_.find(key);
    if (found == devices_.end()) {
        auto row = std::make_unique<QListWidgetItem>();
        row->setData(Qt::UserRole, QByteArray::fromStdString(key));
        row->setData(directRole, direct);
        row->setSizeHint(QSize(170, 56));
        found = devices_.emplace(key, Entry{device, row.get(), direct}).first;
        addItem(row.release());
    }
    found->second.device = device;
    display(found->second);
    return found->second;
}

void DeviceListWidget::display(Entry& entry)
{
    const auto& device = entry.device;
    const auto address = QString("%1:%2").arg(QString::fromStdString(device.ip)).arg(device.tcp_port);
    auto name = QString::fromStdString(device.name);
    if (entry.blocked) name = tr("待核对 · %1").arg(name);
    const auto label = QString("%1\n%2").arg(name, address);
    if (entry.item->text() != label) {
        entry.item->setText(label);
        entry.item->setToolTip(label.toHtmlEscaped());
    }
}

void DeviceListWidget::removeExpired()
{
    removeAnnouncements(false);
}

void DeviceListWidget::clearAnnouncements()
{
    removeAnnouncements(true);
}

void DeviceListWidget::removeAnnouncements(bool all)
{
    const auto cutoff = nowMs() - 8500;
    for (auto entry = devices_.begin(); entry != devices_.end();) {
        if (entry->second.direct || (!all && entry->second.device.last_seen_ms >= cutoff)) {
            ++entry;
            continue;
        }
        entry = removeEntry(entry);
    }
}

DeviceListWidget::Entries::iterator DeviceListWidget::removeEntry(Entries::iterator entry)
{
    // In SingleSelection mode removing the current row can silently select
    // its neighbour. Never retarget a subsequent send without a user click.
    if (entry->second.item == currentItem()) setCurrentRow(-1);
    std::unique_ptr<QListWidgetItem> item(takeItem(row(entry->second.item)));
    return devices_.erase(entry);
}

void DeviceListWidget::clearDevices()
{
    devices_.clear();
    clear();
}

const DeviceListWidget::Entry* DeviceListWidget::selection() const
{
    const auto* item = currentItem();
    if (!item || !item->isSelected()) return nullptr;
    const auto found = devices_.find(keyOf(item));
    return found == devices_.end() ? nullptr : &found->second;
}

bool DeviceListWidget::currentIsDirect() const
{
    const auto* entry = selection();
    return entry && entry->direct;
}

std::optional<DeviceInfo> DeviceListWidget::pendingIdentity() const
{
    if (const auto* entry = selection(); entry && entry->blocked) return entry->device;
    return std::nullopt;
}

std::optional<DeviceInfo> DeviceListWidget::selectedDevice() const
{
    if (const auto* entry = selection(); entry && !entry->blocked) return entry->device;
    return std::nullopt;
}
