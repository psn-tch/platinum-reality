#include "locations.hpp"
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDir>
#include <QFile>
#include <QJSValue>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimeZone>

const QStringList Locations::settingKeys{"network", "autoopen", "sound", "timezone", "extensions"};

Locations::Locations(QString profile, QDBusConnection system, QObject *parent)
    : QObject(parent), m_profile(std::move(profile)), m_system(std::move(system))
{
    QFile file(m_profile + "/locations.json");
    if (file.size() > 256 * 1024 || !file.open(QIODevice::ReadOnly))
        return;
    const auto saved = QJsonDocument::fromJson(file.readAll()).object();
    const auto locations = saved.value("locations").toObject();
    for (auto it = locations.begin(); it != locations.end(); ++it)
        if (validName(it.key()) && it.value().isObject())
        {
            QJsonObject kept;
            const auto held = it.value().toObject();
            for (const auto &key : settingKeys)
                if (held.contains(key))
                    kept.insert(key, held.value(key));
            m_locations.insert(it.key(), kept);
        }
    const auto current = saved.value("current").toString();
    if (m_locations.contains(current))
        m_current = current;
}

QStringList Locations::names() const
{
    auto names = m_locations.keys();
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) { return a.localeAwareCompare(b) < 0; });
    return names;
}

QVariantMap Locations::settings(const QString &name) const
{
    return m_locations.value(name).toObject().toVariantMap();
}

bool Locations::validName(const QString &name) const
{
    const auto trimmed = name.trimmed();
    return !trimmed.isEmpty() && trimmed == name && name.size() <= 63 && !name.contains(QRegularExpression("[\\x00-\\x1f]"));
}

bool Locations::fail(const QString &message)
{
    m_error = message;
    emit changed();
    return false;
}

void Locations::clearError()
{
    if (m_error.isEmpty())
        return;
    m_error.clear();
    emit changed();
}

bool Locations::save()
{
    QDir().mkpath(m_profile);
    QSaveFile file(m_profile + "/locations.json");
    const auto data = QJsonDocument(QJsonObject{{"version", 1}, {"current", m_current}, {"locations", m_locations}}).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return fail(tr("The locations could not be saved."));
    m_error.clear();
    emit changed();
    return true;
}

bool Locations::create(const QString &name)
{
    if (!validName(name))
        return fail(tr("Type a name for the location."));
    if (m_locations.contains(name))
        return fail(tr("There is already a location named “%1”.").arg(name));
    m_locations.insert(name, QJsonObject{});
    return save();
}

bool Locations::duplicate(const QString &from, const QString &name)
{
    if (!m_locations.contains(from))
        return false;
    if (!validName(name))
        return fail(tr("Type a name for the location."));
    if (m_locations.contains(name))
        return fail(tr("There is already a location named “%1”.").arg(name));
    m_locations.insert(name, m_locations.value(from));
    return save();
}

bool Locations::rename(const QString &from, const QString &name)
{
    if (!m_locations.contains(from))
        return false;
    if (from == name)
        return true;
    if (!validName(name))
        return fail(tr("Type a name for the location."));
    if (m_locations.contains(name))
        return fail(tr("There is already a location named “%1”.").arg(name));
    m_locations.insert(name, m_locations.take(from));
    if (m_current == from)
        m_current = name;
    return save();
}

bool Locations::remove(const QString &name)
{
    if (!m_locations.contains(name))
        return false;
    m_locations.remove(name);
    if (m_current == name)
        m_current.clear();
    return save();
}

bool Locations::setSetting(const QString &name, const QString &key, const QVariant &value)
{
    if (!m_locations.contains(name) || !settingKeys.contains(key))
        return false;
    auto location = m_locations.value(name).toObject();
    // From QML a value arrives as a QJSValue, which has no JSON of its own.
    const auto plain = value.metaType() == QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
    if (plain.isValid() && !plain.isNull())
        location.insert(key, QJsonValue::fromVariant(plain));
    else
        location.remove(key);
    m_locations.insert(name, location);
    return save();
}

bool Locations::setCurrent(const QString &name)
{
    if (!name.isEmpty() && !m_locations.contains(name))
        return false;
    if (name == m_current)
        return true;
    m_current = name;
    return save();
}

void Locations::setTimeZone(const QString &zone)
{
    if (!QTimeZone::isTimeZoneIdAvailable(zone.toUtf8()))
    {
        fail(tr("The time zone “%1” is not known on this computer.").arg(zone));
        return;
    }
    if (QString::fromUtf8(QTimeZone::systemTimeZoneId()) == zone)
    {
        emit timeZoneSet(zone);
        return;
    }
    if (!m_system.isConnected())
    {
        fail(tr("The time zone can't be changed here."));
        return;
    }
    auto message = QDBusMessage::createMethodCall("org.freedesktop.timedate1", "/org/freedesktop/timedate1",
                                                  "org.freedesktop.timedate1", "SetTimezone");
    message << zone << true;  // interactive: polkit may ask for a password
    message.setInteractiveAuthorizationAllowed(true);
    auto *watcher = new QDBusPendingCallWatcher(m_system.asyncCall(message, 120000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, zone] {
        watcher->deleteLater();
        const QDBusPendingReply<> reply = *watcher;
        if (reply.isError())
        {
            // A dismissed password box says nothing; anything else, why.
            if (reply.error().name() != "org.freedesktop.DBus.Error.InteractiveAuthorizationRequired" &&
                !reply.error().name().endsWith("AccessDenied"))
                fail(tr("The time zone could not be changed: %1").arg(reply.error().message()));
            return;
        }
        emit timeZoneSet(zone);
    });
}
