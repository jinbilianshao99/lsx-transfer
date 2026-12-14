#pragma once

#include "core/FilePath.h"
#include "core/Transfer.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPromise>
#include <QPushButton>
#include <QTableWidget>
#include <QThreadPool>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

// Private to MainWindow. The transfer core still opens, hashes and validates the
// selected files after confirmation. No clipboard contents or file data here.
class FileSendPreview final : public QDialog {
public:
    using Paths = std::vector<std::filesystem::path>;

    FileSendPreview(const lsx::transfer::DeviceInfo& target,
                    std::shared_ptr<const Paths> files, QWidget* parent)
        : QDialog(parent), files_(files)
    {
        setObjectName("fileSendPreview");
        setWindowTitle(tr("确认发送文件"));
        setMinimumWidth(460);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(20, 18, 20, 18);
        layout->setSpacing(10);
        const auto label = [&](const char* name, const QString& text) {
            auto* item = new QLabel(this);
            item->setObjectName(name);
            item->setTextFormat(Qt::PlainText);
            item->setWordWrap(true);
            item->setText(text);
            layout->addWidget(item);
            return item;
        };
        label("sectionTitle", tr("发送给：") + QString::fromStdString(target.name));
        label("previewEndpoint", tr("接收地址：%1:%2")
              .arg(QString::fromStdString(target.ip)).arg(target.tcp_port));
        summary_ = label("previewSummary", tr("已选择 %1 项，正在统计大小…").arg(files->size()));
        const int shown = static_cast<int>(std::min(files->size(), rowLimit));
        list_ = new QTableWidget(shown, 2, this);
        list_->setObjectName("previewFiles");
        list_->setAccessibleName(tr("待发送文件"));
        list_->setHorizontalHeaderLabels({tr("文件名"), tr("大小")});
        list_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        list_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        list_->verticalHeader()->hide();
        list_->verticalHeader()->setDefaultSectionSize(30);
        list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        list_->setSelectionMode(QAbstractItemView::NoSelection);
        list_->setAlternatingRowColors(true);
        list_->setTextElideMode(Qt::ElideMiddle);
        list_->setFixedHeight(42 + 30 * std::min(shown, 6));
        for (int i = 0; i < shown; ++i)
            list_->setItem(i, 0, new QTableWidgetItem(fileName(files->at(i))));
        layout->addWidget(list_);
        if (files->size() > rowLimit)
            label("previewRemainder", tr("仅显示前 %1 项，另有 %2 项也在本批次中。")
                  .arg(rowLimit).arg(files->size() - rowLimit));
        note_ = label("previewNote", tr("请核对接收设备。发送的是副本，本机文件会保留。"));

        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        auto* cancel = buttons->button(QDialogButtonBox::Cancel);
        cancel->setText(tr("取消"));
        cancel->setObjectName("secondaryButton");
        cancel->setDefault(true);
        cancel->setFocus();
        send_ = buttons->button(QDialogButtonBox::Ok);
        send_->setObjectName("primaryButton");
        send_->setText(tr("确认发送"));
        send_->setAutoDefault(false);
        send_->setEnabled(false);
        connect(buttons, &QDialogButtonBox::accepted, this, &FileSendPreview::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);

        connect(&watcher_, &QFutureWatcher<Summary>::finished, this, [this] {
            // A queued completion can still be delivered after Cancel but before
            // the modal dialog is destroyed. The user's decision is final.
            if (cancelled_) return;
            if (watcher_.isCanceled()) {
                note_->setText(tr("无法读取文件信息，请取消并重新选择。"));
                return;
            }
            try {
                // Only one consumer; move the stamps instead of copying a large batch on the UI thread.
                auto value = watcher_.future().takeResult();
                if (confirming_ && !value.invalid && value.error.isEmpty() &&
                    value.stamps == stamps_) {
                    QDialog::accept();
                    return;
                }
                display(value);
                if (confirming_ && send_->isEnabled())
                    note_->setText(tr("文件大小或修改时间已变化，已刷新预览。请核对后再次确认发送。"));
                stamps_ = std::move(value.stamps);
            } catch (...) {
                summary_->setText(tr("无法读取文件信息，请取消并重新选择。"));
            }
        });
        inspectAsync();
    }

    ~FileSendPreview() override
    {
        if (watcher_.isRunning()) watcher_.cancel();
    }

    void accept() override
    {
        if (cancelled_ || !send_->isEnabled()) return;
        send_->setEnabled(false);
        confirming_ = true;
        note_->setText(tr("正在复核文件信息，仍可取消…"));
        inspectAsync();
    }

    void reject() override
    {
        cancelled_ = true;
        if (watcher_.isRunning()) watcher_.cancel();
        QDialog::reject();
    }

private:
    static constexpr std::size_t rowLimit = 12;
    enum class Issue { None, Directory, NotFile, Unavailable, TooLarge };
    struct Entry {
        qint64 size = 0;
        Issue issue = Issue::None;
    };
    using Stamp = std::pair<qint64, std::filesystem::file_time_type>;
    struct Summary {
        std::array<Entry, rowLimit> rows{};
        std::vector<Stamp> stamps;
        QString error;
        std::size_t count = 0, invalid = 0;
        qint64 bytes = 0;
        std::filesystem::path firstInvalid;
        Issue issue = Issue::None;
    };

    static QString fileName(const std::filesystem::path& path)
    {
        const auto name = path.filename();
        return QString::fromStdString((name.empty() ? path : name).u8string());
    }

    void inspectAsync()
    {
        // Queued work holds no widgets or strong path references. Cancellation
        // never waits on a slow filesystem call. Only the GUI receives finished.
        auto promise = std::make_shared<QPromise<Summary>>();
        promise->start();
        watcher_.setFuture(promise->future());
        QThreadPool::globalInstance()->start(
            [promise, paths = std::weak_ptr<const Paths>(files_), confirming = confirming_] {
                try {
                    if (const auto files = paths.lock(); files && !promise->isCanceled())
                        promise->addResult(inspect(*files, *promise, confirming));
                } catch (...) {
                    promise->setException(std::current_exception());
                }
                promise->finish();
            });
    }

    static Summary inspect(const Paths& files, const QPromise<Summary>& promise, bool confirming)
    {
        namespace fs = std::filesystem;
        Summary value;
        value.stamps.reserve(files.size());
        for (const auto& path : files) {
            if (promise.isCanceled()) return {};
            Entry entry;
            const auto source = lsx::transfer::ioPath(path);
            std::error_code error;
            const auto status = fs::status(source, error);
            if (error || !fs::exists(status)) entry.issue = Issue::Unavailable;
            else if (fs::is_directory(status)) entry.issue = Issue::Directory;
            else if (!fs::is_regular_file(status)) entry.issue = Issue::NotFile;
            else {
                const auto size = fs::file_size(source, error);
                fs::file_time_type modified;
                if (!error) modified = fs::last_write_time(source, error);
                if (error) entry.issue = Issue::Unavailable;
                else if (size > static_cast<std::uintmax_t>((std::numeric_limits<qint64>::max)() - value.bytes))
                    entry.issue = Issue::TooLarge;
                else {
                    entry.size = static_cast<qint64>(size);
                    value.bytes += entry.size;
                    value.stamps.emplace_back(entry.size, modified);
                }
            }
            if (entry.issue != Issue::None) {
                ++value.invalid;
                if (value.invalid == 1) {
                    value.issue = entry.issue;
                    value.firstInvalid = path;
                }
            }
            if (value.count < rowLimit) value.rows[value.count] = entry;
            ++value.count;
        }
        // Names cannot change in this immutable selection. Use the same rules
        // as TransferManager, without duplicating protocol constraints here.
        if (!confirming && !value.invalid && !promise.isCanceled()) {
            try {
                lsx::transfer::checkFileSelection(files);
            } catch (const std::runtime_error& error) {
                value.error = QString::fromUtf8(error.what());
            }
        }
        return value;
    }

    static QString diagnostic(Issue issue)
    {
        switch (issue) {
            case Issue::Directory: return tr("文件夹不支持直接发送，请选择里面的文件");
            case Issue::NotFile: return tr("只能发送普通文件");
            case Issue::TooLarge: return tr("总大小超出传输上限，请分批发送");
            default: return tr("文件不存在或大小未知，请确认文件可用");
        }
    }

    void display(const Summary& value)
    {
        const QLocale locale;
        for (int i = 0; i < list_->rowCount(); ++i) {
            const auto& entry = value.rows[i];
            const auto text = entry.issue == Issue::None ? locale.formattedDataSize(entry.size) :
                              entry.issue == Issue::Directory ? tr("文件夹") : tr("不可用");
            list_->setItem(i, 1, new QTableWidgetItem(text));
        }
        if (value.invalid) {
            auto summary = tr("共 %1 项，其中 %2 项无法发送 · 总大小未知")
                           .arg(value.count).arg(value.invalid);
            if (value.count > value.invalid)
                summary += tr("（已统计 %1）").arg(locale.formattedDataSize(value.bytes));
            summary_->setText(summary);
            note_->setText(diagnostic(value.issue) + tr("：") + fileName(value.firstInvalid));
            return;
        }
        summary_->setText(tr("%1 个文件 · 总大小 %2").arg(value.count).arg(locale.formattedDataSize(value.bytes)));
        if (!value.error.isEmpty()) {
            note_->setText(tr("不能发送此批次：") + value.error);
            return;
        }
        send_->setEnabled(true);
    }

    QLabel* summary_ = nullptr;
    QLabel* note_ = nullptr;
    QTableWidget* list_ = nullptr;
    QPushButton* send_ = nullptr;
    std::shared_ptr<const Paths> files_;
    std::vector<Stamp> stamps_;
    bool confirming_ = false, cancelled_ = false;
    QFutureWatcher<Summary> watcher_;
};
