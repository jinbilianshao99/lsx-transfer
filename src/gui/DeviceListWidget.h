#pragma once

#include "core/Protocol.h"

#include <QListWidget>
#include <map>
#include <optional>

class DeviceListWidget : public QListWidget {
public:
    explicit DeviceListWidget(QWidget* parent = nullptr);
    void found(const lsx::transfer::DeviceInfo& device);
    bool addDirect(const lsx::transfer::DeviceInfo& device);
    // A conflicting row is never a send target until explicitly verified.
    std::optional<lsx::transfer::DeviceInfo> pendingIdentity() const;
    bool confirmIdentity(const lsx::transfer::DeviceInfo& expected);
    bool currentIsDirect() const;
    void removeDirect();
    void removeExpired();
    void clearAnnouncements();
    void clearDevices();
    std::optional<lsx::transfer::DeviceInfo> selectedDevice() const;

private:
    void removeAnnouncements(bool all);
    struct Entry {
        lsx::transfer::DeviceInfo device;
        QListWidgetItem* item;
        bool direct;
        bool blocked = false;
    };
    using Entries = std::map<std::string, Entry>;
    Entries devices_;
    const Entry* selection() const;
    Entry& upsert(const std::string& key, const lsx::transfer::DeviceInfo& device, bool direct);
    void display(Entry& entry);
    void pin(Entry& entry);
    Entries::iterator removeEntry(Entries::iterator entry);
};
