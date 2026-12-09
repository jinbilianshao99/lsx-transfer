#include "gui/DeviceListWidget.h"

using namespace lsx::transfer;

DeviceListWidget::DeviceListWidget(QWidget* parent) : QListWidget(parent)
{
    setObjectName("deviceList");
    setAccessibleName(tr("局域网设备"));
    setSelectionMode(SingleSelection);
    setAlternatingRowColors(true);
    setSpacing(2);
}

void DeviceListWidget::found(const DeviceInfo& device)
{
    auto found = devices_.find(device.device_id);
    if (found == devices_.end()) {
        auto row = std::make_unique<QListWidgetItem>();
        row->setData(Qt::UserRole, QString::fromStdString(device.device_id));
        row->setSizeHint(QSize(170, 48));
        found = devices_.emplace(device.device_id, Entry{device, row.get()}).first;
        addItem(row.release());
    }
    found->second.device = device;
    const auto address = QString("%1:%2").arg(QString::fromStdString(device.ip)).arg(device.tcp_port);
    const auto label = QString("%1\n%2").arg(QString::fromStdString(device.name), address);
    auto* item = found->second.item;
    if (item->text() != label) item->setText(label);
}

void DeviceListWidget::removeExpired()
{
    const auto cutoff = nowMs() - 7000;
    for (auto entry = devices_.begin(); entry != devices_.end();) {
        if (entry->second.device.last_seen_ms >= cutoff) {
            ++entry;
            continue;
        }
        std::unique_ptr<QListWidgetItem> row(takeItem(this->row(entry->second.item)));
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
