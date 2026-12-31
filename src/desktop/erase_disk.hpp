#pragma once
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QVariantMap>

// Erase Disk (docs/erase-disk.md; Lily Hewitt, 2026-12-31): Special ▸ Erase Disk… for a removable disk.
// The helper platinum-erase-disk describes the disk mounted at a folder (no administrator) and erases it
// through pkexec (an administrator's password, every time). Injectable for tests.
class EraseDisk final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    // The disk being asked about: {device, name, model, size, formats [{id, title}], current, refusal}.
    Q_PROPERTY(QVariantMap disk READ disk NOTIFY changed)
    Q_PROPERTY(bool describing READ describing NOTIFY changed)
    // Erasing (the password box may be on screen), and what it is doing now.
    Q_PROPERTY(bool erasing READ erasing NOTIFY changed)
    Q_PROPERTY(QString progress READ progress NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
  public:
    // `elevate` runs the helper as root ({"pkexec"}); empty runs it directly (tests).
    EraseDisk(QString helper, QStringList elevate = {"pkexec"}, QObject *parent = nullptr);
    ~EraseDisk() override;
    bool available() const;
    QVariantMap disk() const { return m_disk; }
    bool describing() const { return m_describe.state() != QProcess::NotRunning; }
    bool erasing() const { return m_erase.state() != QProcess::NotRunning; }
    QString progress() const { return m_progress; }
    QString error() const { return m_error; }
    Q_INVOKABLE void describe(const QString &mountPoint);
    // The described disk, in one of its formats, with this name.
    Q_INVOKABLE void erase(const QString &format, const QString &name);

  signals:
    void changed();
    void described();
    // The disk was erased: its new volume can be mounted (removable media look again).
    void erased(QString device);

  private:
    void read(QProcess *process);
    void finished(QProcess *process, int code, QProcess::ExitStatus status);
    QString m_helper;
    QStringList m_elevate;
    QProcess m_describe, m_erase;
    QVariantMap m_disk;
    QString m_progress, m_error, m_done;
    bool m_reported = false;
};
