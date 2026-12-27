// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_UI_SHADOW_COPIES_DIALOG_H
#define HOST_UI_SHADOW_COPIES_DIALOG_H
#include <QDialog>
#include <memory>
namespace qt_base { class ShadowCopiesWidget; }
namespace host {
class ShadowCopiesCollector;
// The entry point launches this dialog in an elevated Host UI process.
class ShadowCopiesDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ShadowCopiesDialog(QWidget* parent = nullptr);
    ~ShadowCopiesDialog() final;
protected:
    void closeEvent(QCloseEvent* event) final;
private:
    std::unique_ptr<ShadowCopiesCollector> collector_;
    qt_base::ShadowCopiesWidget* widget_ = nullptr;
};
}
#endif
