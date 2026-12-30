#pragma once
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QVariantList>

// Startup Disk (docs/startup-disk.md; Lily Hewitt, 2026-12-30): the systems systemd-boot can start,
// and the one it starts by default. The helper platinum-startup-disk lists them (no administrator)
// and sets the default through pkexec (an administrator's password). Injectable for tests.
class StartupDisk final : public QObject
{
    Q_OBJECT
    // The helper is installed.
    Q_PROPERTY(bool available READ available NOTIFY changed)
    // [{id, title, version, default, current}] in the boot menu's order.
    Q_PROPERTY(QVariantList entries READ entries NOTIFY changed)
    // The default is being changed (the password box may be on screen).
    Q_PROPERTY(bool changing READ changing NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
  public:
    // `elevate` runs the helper as root ({"pkexec"}); empty runs it directly (tests).
    StartupDisk(QString helper, QStringList elevate = {"pkexec"}, QObject *parent = nullptr);
    ~StartupDisk() override;
    bool available() const;
    QVariantList entries() const { return m_entries; }
    bool changing() const { return m_set.state() != QProcess::NotRunning; }
    QString error() const { return m_error; }
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void setDefault(const QString &id);

  signals:
    void changed();

  private:
    void finished(QProcess *process, int code, QProcess::ExitStatus status);
    QString m_helper;
    QStringList m_elevate;
    QProcess m_list, m_set;
    QVariantList m_entries;
    QString m_error;
};
