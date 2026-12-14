#pragma once

#include "core/Transfer.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>

// Only fixed core messages and the checked numeric endpoint enter this report.
// Never copy the raw exception, remote name, local filename or clipboard payload.
inline QString diagnosticText(const lsx::transfer::Diagnostic& diagnostic)
{
    const auto& stage = diagnostic.stage;
    const auto label = stage == "target" ? QObject::tr("目标地址") :
                       stage == "connect" ? QObject::tr("连接") :
                       stage == "handshake" ? QObject::tr("协议握手") :
                       stage == "prepare" ? QObject::tr("传输准备") :
                       stage == "auth" ? QObject::tr("身份验证") :
                       stage == "offer" ? QObject::tr("接收确认") :
                       stage == "storage" ? QObject::tr("接收存储") :
                       stage == "transfer" ? QObject::tr("数据传输") :
                       stage == "commit" ? QObject::tr("提交与回执") : QObject::tr("其他");
    return QObject::tr("%1\n\n阶段：%2（%3 / %4）\n排查建议：%5")
        .arg(QString::fromStdString(diagnostic.message), label,
             QString::fromStdString(stage), QString::fromStdString(diagnostic.code),
             QString::fromStdString(diagnostic.hint));
}

class DiagnosticDialog final : public QDialog {
public:
    DiagnosticDialog(QWidget* parent, const QString& title,
                     const std::function<bool(QWidget&, const QString&)>& writeClipboard)
        : QDialog(parent)
    {
        setObjectName("diagnosticDialog");
        setWindowTitle(title);
        setAttribute(Qt::WA_DeleteOnClose);
        setMinimumWidth(410);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(20, 18, 20, 18);
        layout->setSpacing(14);
        report_ = new QLabel(this);
        report_->setObjectName("diagnosticReport");
        report_->setWordWrap(true);
        report_->setTextFormat(Qt::PlainText);
        report_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        layout->addWidget(report_);
        auto* feedback = new QLabel(this);
        feedback->setObjectName("hostCaption");
        feedback->setWordWrap(true);
        feedback->setText(tr("复制会覆盖当前剪贴板。对外分享前请隐去私人地址。"));
        layout->addWidget(feedback);
        auto* buttons = new QDialogButtonBox(this);
        copy_ = buttons->addButton(tr("复制诊断"), QDialogButtonBox::ActionRole);
        copy_->setObjectName("copyDiagnostic");
        copy_->setEnabled(false);
        close_ = buttons->addButton(tr("取消"), QDialogButtonBox::RejectRole);
        close_->setDefault(true);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(copy_, &QPushButton::clicked, this,
                [this, writeClipboard, note = QPointer<QLabel>(feedback)] {
            // Clipboard backends can process native events while writing.
            const auto text = report_->text();
            const auto write = writeClipboard;
            const bool copied = write(*this, text);
            if (note) note->setText(copied ? tr("已复制诊断。对外分享前请核对并隐去私人地址。")
                                          : tr("复制失败。可选中上方文字后手动复制。"));
        });
        layout->addWidget(buttons);
    }

    void showText(const QString& text, bool ready = true)
    {
        report_->setText(text);
        copy_->setEnabled(ready);
        close_->setText(ready ? tr("关闭") : tr("取消"));
        adjustSize();
    }

private:
    QLabel* report_;
    QPushButton *copy_, *close_;
};
