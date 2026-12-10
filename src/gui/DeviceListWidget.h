#pragma once

#include "core/Protocol.h"

#include <QListWidget>
#include <map>
#include <optional>

class DeviceListWidget : public QListWidget {
public:
    explicit DeviceListWidget(QWidget* parent = nullptr);
    void found(const lsx::transfer::DeviceInfo& device);
    void addDirect(const lsx::transfer::DeviceInfo& device);
    void removeExpired();
    void clearDevices();
    std::optional<lsx::transfer::DeviceInfo> selectedDevice() const;

private:
    void upsert(const std::string& key, const lsx::transfer::DeviceInfo& device, bool direct);
    struct Entry {
        lsx::transfer::DeviceInfo device;
        QListWidgetItem* item;
        bool direct;
    };
    std::map<std::string, Entry> devices_;
};
