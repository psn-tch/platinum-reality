#pragma once
#include <QDialog>
#include <QIcon>
#include <QVariantMap>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;

// View ▸ View Options… for a Finder window, as 9.2.2's “<folder> View Options” (Lily Hewitt's VM, 2026-12-31):
// the folder and whether it uses the Standard views, then its view's options (icons and buttons: the
// arrangement and size; a list: relative dates, folder sizes, the icon size and the columns), Set to Standard
// Views, Cancel and OK. options() is FinderPreferences::checkedView's map.
class ViewOptionsDialog final : public QDialog
{
    Q_OBJECT
  public:
    ViewOptionsDialog(const QString &folder, const QIcon &icon, const QString &kind, const QVariantMap &options,
                      bool standard, QVariantMap standardOptions, QWidget *parent = nullptr);
    QVariantMap options() const;
    bool standard() const { return m_standard; }

  private:
    void display(const QVariantMap &options);
    void edited();
    QString m_kind;
    QVariantMap m_standardOptions;
    bool m_standard;
    QLabel *m_views = nullptr;
    QPushButton *m_setStandard = nullptr;
    QButtonGroup *m_arrangement = nullptr, *m_size = nullptr;
    QComboBox *m_keepBy = nullptr;
    QCheckBox *m_relative = nullptr, *m_folderSizes = nullptr;
    QList<std::pair<QString, QCheckBox *>> m_columns;
    bool m_showing = false;
};
