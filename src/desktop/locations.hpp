#pragma once
#include <QDBusConnection>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QVariantMap>

// Location Manager (docs/location-manager.md; Lily Hewitt, 2026-12-30), as 9.2.2's: named sets of
// settings (the Wi-Fi network to join, the sound level, the time zone, the Extensions Manager set),
// one of them current. This keeps the sets in <profile>/locations.json; the panel reads each
// setting from its own control panel's service and applies it there. The time zone goes through
// systemd-timedated, which asks for a password itself; tests pass no bus.
class Locations final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QStringList names READ names NOTIFY changed)
    // "" is None (Off).
    Q_PROPERTY(QString current READ current NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
  public:
    // The settings a location can hold, in 9.2.2's list order.
    static const QStringList settingKeys;
    Locations(QString profile, QDBusConnection system = QDBusConnection(QString()), QObject *parent = nullptr);
    QStringList names() const;
    QString current() const { return m_current; }
    QString error() const { return m_error; }
    // {key: value} for each setting the location holds.
    Q_INVOKABLE QVariantMap settings(const QString &name) const;
    Q_INVOKABLE bool create(const QString &name);
    Q_INVOKABLE bool duplicate(const QString &from, const QString &name);
    Q_INVOKABLE bool rename(const QString &from, const QString &name);
    Q_INVOKABLE bool remove(const QString &name);
    // Hold `value` for `key` in the location; an invalid value takes the setting out.
    Q_INVOKABLE bool setSetting(const QString &name, const QString &key, const QVariant &value);
    Q_INVOKABLE bool setCurrent(const QString &name);
    Q_INVOKABLE void clearError();
    // systemd-timedated's SetTimezone, asking for a password if it must.
    Q_INVOKABLE void setTimeZone(const QString &zone);

  signals:
    void changed();
    void timeZoneSet(QString zone);

  private:
    bool fail(const QString &message);
    bool validName(const QString &name) const;
    bool save();
    QString m_profile, m_current, m_error;
    QJsonObject m_locations;
    QDBusConnection m_system;
};
