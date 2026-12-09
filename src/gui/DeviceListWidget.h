#pragma once

#include "core/Protocol.h"

#include <QListWidget>
#include <map>
#include <optional>

class DeviceListWidget : public QListWidget {
public:
    explicit DeviceListWidget(QWidget* parent = nullptr);
    void found(const lsx::transfer::DeviceInfo& device);
    void removeExpired();
    void clearDevices();
    std::optional<lsx::transfer::DeviceInfo> selectedDevice() const;

private:
    struct Entry {
        lsx::transfer::DeviceInfo device;
        QListWidgetItem* item;
    };
    std::map<std::string, Entry> devices_;
};
