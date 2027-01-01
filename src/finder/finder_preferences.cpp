#include "finder_preferences.hpp"
#include "balloon_help.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSize>

namespace
{
const QString fileName = "finder-preferences.json";
// The delay slider's stops, Short to Long; Long is the Finder's one second.
constexpr int delays[] = {300, 500, 700, 850, 1000};
const QStringList arrangements{"none", "grid", "keep"};
const QStringList orders{"name", "modified", "created", "size", "kind", "label"};
const QStringList columnNames{"modified", "created", "size", "kind", "label", "comments", "version"};
QString pick(const QVariant &value, const QStringList &allowed, const QString &otherwise)
{
    const auto text = value.toString();
    return allowed.contains(text) ? text : otherwise;
}
bool flag(const QVariantMap &map, const QString &key, bool otherwise)
{
    return map.value(key).metaType().id() == QMetaType::Bool ? map.value(key).toBool() : otherwise;
}
} // namespace

FinderPreferences::FinderPreferences(QString profile, QObject *parent)
    : QObject(parent), m_profile(QDir(profile).absolutePath()), m_labelNames(defaultLabelNames())
{
    load();
    // Another process (the desktop, a Finder window) can change the file: atomic saves replace it,
    // so the folder is watched as well as the file.
    if (QFileInfo(m_profile).isDir())
        m_watcher.addPath(m_profile);
    const auto reload = [this]
    {
        const auto before = std::tuple(m_simpleFinder, m_springLoaded, m_springDelay, m_gridSpacing, m_balloons,
                                       m_labelNames, m_standard, m_desktop, m_desktopButtons);
        load();
        if (before != std::tuple(m_simpleFinder, m_springLoaded, m_springDelay, m_gridSpacing, m_balloons,
                                 m_labelNames, m_standard, m_desktop, m_desktopButtons))
        {
            ++m_revision;
            emit changed();
        }
    };
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, reload);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, reload);
}

QStringList FinderPreferences::defaultLabelNames()
{
    // 9.2.2's (Finder ▸ Preferences ▸ Labels, Lily Hewitt's VM, 2026-12-31).
    return {"Essential", "Hot", "In Progress", "Cool", "Personal", "Project 1", "Project 2"};
}

int FinderPreferences::springDelayMs() const
{
    return delays[qBound(0, m_springDelay, 4)];
}

QVariantMap FinderPreferences::checkedView(const QString &kind, const QVariantMap &options)
{
    if (kind == "list")
    {
        // 9.2.2's Standard list: relative dates; Date Modified, Size and Kind; medium icons.
        const auto given = options.value("columns").toMap();
        QVariantMap columns;
        for (const auto &name : columnNames)
            columns.insert(name, flag(given, name, name == "modified" || name == "size" || name == "kind"));
        return {{"relativeDate", flag(options, "relativeDate", true)},
                {"folderSizes", flag(options, "folderSizes", false)},
                {"iconSize", pick(options.value("iconSize"), {"small", "medium", "large"}, "medium")},
                {"columns", columns}};
    }
    return {{"arrangement", pick(options.value("arrangement"), arrangements, "none")},
            {"keepBy", pick(options.value("keepBy"), orders, "name")},
            {"size", pick(options.value("size"), {"small", "large"}, "large")}};
}

QVariantMap FinderPreferences::standardView(const QString &kind) const
{
    return checkedView(kind == "button" || kind == "list" ? kind : "icon", m_standard.value(kind).toMap());
}

void FinderPreferences::setStandardView(const QString &kind, const QVariantMap &options)
{
    if (kind != "icon" && kind != "button" && kind != "list")
        return;
    const auto checked = checkedView(kind, options);
    if (standardView(kind) == checked)
        return;
    m_standard.insert(kind, checked);
    save();
}

QVariantMap FinderPreferences::desktopView() const
{
    auto view = m_desktop.isEmpty() ? standardView("icon") : checkedView("icon", m_desktop);
    view.insert("standard", m_desktop.isEmpty());
    return view;
}

void FinderPreferences::setDesktopView(const QVariantMap &options)
{
    const auto checked = checkedView("icon", options);
    if (!m_desktop.isEmpty() && checked == m_desktop)
        return;
    m_desktop = checked;
    save();
}

void FinderPreferences::setDesktopStandard()
{
    if (m_desktop.isEmpty())
        return;
    m_desktop.clear();
    save();
}

QVariantMap FinderPreferences::balloonText(const QString &what) const
{
    const auto [title, text] = BalloonHelp::balloonText(what, m_balloons);
    return {{"title", title}, {"text", text}};
}

QSize FinderPreferences::iconGrid(bool smallIcons) const
{
    const bool tight = m_gridSpacing == "tight";
    // Small icons put the name beside the icon; large ones under it.
    return smallIcons ? (tight ? QSize(136, 22) : QSize(168, 26)) : (tight ? QSize(80, 70) : QSize(96, 78));
}

void FinderPreferences::setSimpleFinder(bool on)
{
    if (on != m_simpleFinder)
        m_simpleFinder = on, save();
}
void FinderPreferences::setSpringLoaded(bool on)
{
    if (on != m_springLoaded)
        m_springLoaded = on, save();
}
void FinderPreferences::setSpringDelay(int stop)
{
    stop = qBound(0, stop, 4);
    if (stop != m_springDelay)
        m_springDelay = stop, save();
}
void FinderPreferences::setGridSpacing(const QString &spacing)
{
    const auto checked = pick(spacing, {"tight", "wide"}, m_gridSpacing);
    if (checked != m_gridSpacing)
        m_gridSpacing = checked, save();
}
void FinderPreferences::setDesktopButtons(bool on)
{
    if (on != m_desktopButtons)
        m_desktopButtons = on, save();
}
void FinderPreferences::setBalloons(bool on)
{
    if (on != m_balloons)
        m_balloons = on, save();
}
void FinderPreferences::setLabelNames(const QStringList &names)
{
    auto checked = defaultLabelNames();
    for (int i = 0; i < 7 && i < names.size(); ++i)
    {
        const auto name = names.at(i).simplified().left(31);
        if (!name.isEmpty())
            checked[i] = name;
    }
    if (checked != m_labelNames)
        m_labelNames = checked, save();
}
void FinderPreferences::setLabelName(int label, const QString &name)
{
    if (label < 1 || label > 7)
        return;
    auto names = m_labelNames;
    names[label - 1] = name;
    setLabelNames(names);
}

void FinderPreferences::load()
{
    const QString path = m_profile + "/" + fileName;
    QFile input(path);
    if (!QFileInfo(path).isSymLink() && input.open(QIODevice::ReadOnly) && input.size() <= 64 * 1024)
    {
        const auto object = QJsonDocument::fromJson(input.read(64 * 1024 + 1)).object().toVariantMap();
        if (object.value("version").toInt() == 1)
        {
            m_simpleFinder = flag(object, "simpleFinder", false);
            m_springLoaded = flag(object, "springLoaded", true);
            m_springDelay = object.contains("springDelay") ? qBound(0, object.value("springDelay").toInt(), 4) : 4;
            m_gridSpacing = pick(object.value("gridSpacing"), {"tight", "wide"}, "wide");
            m_balloons = flag(object, "balloons", false);
            m_desktopButtons = flag(object, "desktopButtons", false);
            m_labelNames = defaultLabelNames();
            const auto names = object.value("labelNames").toList();
            for (int i = 0; i < 7 && i < names.size(); ++i)
                if (const auto name = names.at(i).toString().simplified().left(31); !name.isEmpty())
                    m_labelNames[i] = name;
            m_standard.clear();
            const auto standard = object.value("standardViews").toMap();
            for (const auto &kind : {QStringLiteral("icon"), QStringLiteral("button"), QStringLiteral("list")})
                if (standard.contains(kind))
                    m_standard.insert(kind, checkedView(kind, standard.value(kind).toMap()));
            m_desktop = object.value("desktopView").toMap().isEmpty()
                            ? QVariantMap() : checkedView("icon", object.value("desktopView").toMap());
        }
    }
    if (QFileInfo::exists(path) && !m_watcher.files().contains(path))
        m_watcher.addPath(path);
}

void FinderPreferences::save()
{
    const QVariantMap object{{"version", 1},
                             {"simpleFinder", m_simpleFinder},
                             {"springLoaded", m_springLoaded},
                             {"springDelay", m_springDelay},
                             {"gridSpacing", m_gridSpacing},
                             {"balloons", m_balloons},
                             {"desktopButtons", m_desktopButtons},
                             {"labelNames", m_labelNames},
                             {"standardViews", m_standard},
                             {"desktopView", m_desktop}};
    const auto bytes = QJsonDocument(QJsonObject::fromVariantMap(object)).toJson();
    QSaveFile file(m_profile + "/" + fileName);
    if (!QDir().mkpath(m_profile) || QFileInfo(file.fileName()).isSymLink() || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit())
        emit errorOccurred("The Finder's preferences could not be saved.");
    ++m_revision;
    emit changed();
}
