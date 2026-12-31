#include "application_catalog.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QSaveFile>
#include <QSet>
#include <QtConcurrent>
#include <algorithm>

using namespace frankenstein::applications;
namespace
{
constexpr auto editorId = "org.frankenstein.Editor.desktop";
constexpr auto bluetoothId = "org.frankenstein.Bluetooth.desktop";
constexpr auto controlPanelsId = "org.frankenstein.ControlPanels.desktop";
QString panelAction(const DesktopEntry &entry)
{
    if (!entry.filename.isEmpty())
        return {};
    return entry.id == bluetoothId ? QString("bluetooth")
           : entry.id == controlPanelsId ? QString("control-panels-window") : QString();
}
QVector<DesktopEntry> builtins(const QString &workspace, const QString &profile,
                               const QString &binaryDirectory)
{
    auto literal = [](QString value) { return value.replace('%', "%%"); };
    DesktopEntry editor;
    editor.id = editorId;
    editor.name = "Editor";
    editor.comment = "Create and edit text documents.";
    editor.tokens = {literal(binaryDirectory + "/frankenstein-editor"), "%f"};
    editor.documentCode = 'f';
    editor.mimeTypes = {"text/plain", "application/json", "application/xml", "application/x-desktop"};
    DesktopEntry finder;
    finder.id = "org.frankenstein.Finder.desktop";
    finder.name = "Finder";
    finder.comment = "Open your hard disk and its folder windows.";
    finder.tokens = {literal(binaryDirectory + "/frankenstein-finder"), "--root", literal(workspace),
                      "--profile", literal(profile)};
    DesktopEntry bluetooth;
    bluetooth.id = bluetoothId;
    bluetooth.name = "Bluetooth";
    bluetooth.comment = "Connect, pair and manage Bluetooth devices.";
    bluetooth.keywords = {"Control Panel", "wireless", "headphones", "keyboard", "mouse"};
    // The Control Panels window; each panel is chosen inside it.
    DesktopEntry panels;
    panels.id = controlPanelsId;
    panels.name = "Control Panels";
    panels.comment = "Appearance, network, sound, monitors and the other settings.";
    panels.keywords = {"Settings", "Preferences", "System", "Network", "Wi-Fi", "WiFi", "Internet", "Sound",
                       "Monitors", "Display", "Appearance", "Desktop Picture", "Wallpaper"};
    return {editor, finder, bluetooth, panels};
}
struct Scan
{
    QVector<DesktopEntry> entries;
    QString notice;
};
Scan scanApplications(const QStringList &directories, QVector<DesktopEntry> entries,
                        const QProcessEnvironment &environment)
{
    Scan result{std::move(entries), {}};
    QSet<QString> seen;
    for (const auto &entry : result.entries)
        seen.insert(entry.id);
    qsizetype visited = 0;
    qint64 bytes = 0;
    for (const auto &directory : directories)
    {
        QStringList paths;
        QDirIterator iterator(directory, {"*.desktop"}, QDir::Files | QDir::AllDirs | QDir::NoDotAndDotDot,
                              QDirIterator::Subdirectories);
        while (iterator.hasNext())
        {
            if (++visited > 8192)
            {
                result.notice = "The application list reached its size limit.";
                break;
            }
            const auto path = iterator.next();
            if (iterator.fileInfo().isFile()) paths.push_back(path);
        }
        paths.sort();
        for (const auto &path : paths)
        {
            auto id = QDir(directory).relativeFilePath(path).replace('/', '-');
            if (seen.contains(id))
                continue;
            seen.insert(id); // A hidden/invalid user entry still masks a lower-priority entry.
            if (bytes >= 64 * 1024 * 1024 || result.entries.size() >= 4096)
            {
                result.notice = "The application list reached its size limit.";
                break;
            }
            auto entry = readDesktopEntry(path, id, environment);
            bytes += entry.sourceBytes;
            if (!entry.hidden && !entry.name.isEmpty())
                result.entries.push_back(std::move(entry));
        }
        if (!result.notice.isEmpty())
            break;
    }
    std::sort(result.entries.begin(), result.entries.end(), [](const auto &a, const auto &b)
    {
        const int order = QString::localeAwareCompare(a.name, b.name);
        return order == 0 ? a.id < b.id : order < 0;
    });
    return result;
}
} // namespace

ApplicationCatalog::ApplicationCatalog(QStringList directories, QString workspace,
    QString profile, QString binaryDirectory, QObject *parent)
    : QAbstractListModel(parent), m_directories(std::move(directories)),
      m_workspace(QDir(workspace).absolutePath()), m_profile(QDir(profile).absolutePath()),
      m_binaryDirectory(std::move(binaryDirectory)),
      m_entries(builtins(m_workspace, m_profile, m_binaryDirectory))
{
    QFile input(m_profile + "/associations.json");
    if (input.open(QIODevice::ReadOnly) && input.size() <= 128 * 1024)
    {
        const auto object = QJsonDocument::fromJson(input.read(128 * 1024 + 1)).object();
        if (object.value("version").toInt() == 1)
        {
            const auto types = object.value("types").toObject();
            for (auto it = types.begin(); it != types.end() && m_associations.size() < 1024; ++it)
                if (it.key().size() <= 256 && it.value().isString() && it.value().toString().size() <= 1024)
                    m_associations[it.key()] = it.value().toString();
        }
    }
    filter();
}
int ApplicationCatalog::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : count();
}
QHash<int, QByteArray> ApplicationCatalog::roleNames() const
{
    return {{IdRole, "applicationId"}, {NameRole, "displayName"}, {DescriptionRole, "description"},
             {LaunchableRole, "launchable"}, {ReasonRole, "unavailableReason"}};
}
QVariant ApplicationCatalog::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= count())
        return {};
    const auto &entry = m_entries[m_visible[index.row()]];
    switch (role)
    {
    case IdRole: return entry.id;
    case NameRole: return entry.name;
    case DescriptionRole: return entry.comment;
    case LaunchableRole: return reason(entry).isEmpty();
    case ReasonRole: return reason(entry);
    default: return {};
    }
}
QVariantMap ApplicationCatalog::item(int row) const
{
    if (row < 0 || row >= count())
        return {};
    const auto &entry = m_entries[m_visible[row]];
    const auto unavailable = reason(entry);
    return {{"id", entry.id}, {"name", entry.name}, {"description", entry.comment},
            {"launchable", unavailable.isEmpty()}, {"reason", unavailable}, {"file", entry.filename}};
}
void ApplicationCatalog::setQuery(QString query)
{
    if (m_query == query) return;
    m_query = std::move(query); filter(); emit filterChanged();
}
void ApplicationCatalog::setDocument(QString document)
{
    if (m_document == document) return;
    m_document = std::move(document);
    m_documentType = m_document.isEmpty() ? QMimeType() : QMimeDatabase().mimeTypeForFile(m_document);
    filter(); emit filterChanged();
}
void ApplicationCatalog::setShowAll(bool value)
{
    if (m_showAll == value) return;
    m_showAll = value; filter(); emit filterChanged();
}
QString ApplicationCatalog::reason(const DesktopEntry &entry) const
{
    if (!panelAction(entry).isEmpty())
        return m_document.isEmpty() ? QString() : QString("Control panels cannot open documents.");
    return planLaunch(entry, m_document.isEmpty() ? QStringList{} : QStringList{m_document},
                        m_workspace, QProcessEnvironment::systemEnvironment()).error;
}
bool ApplicationCatalog::matchesDocument(const DesktopEntry &entry) const
{
    if (m_document.isEmpty()) return !entry.noDisplay;
    if (m_document.endsWith(".desktop", Qt::CaseInsensitive)) return entry.id == editorId;
    if (!entry.documentCode) return false;
    if (m_showAll) return true;
    return std::any_of(entry.mimeTypes.begin(), entry.mimeTypes.end(), [&](const auto &name)
                       { return m_documentType.name() == name || m_documentType.inherits(name); });
}
namespace
{
// How well a name answers the search, best first: the name itself, the name's start, the start of
// a word in it, anywhere in it, then only in its description or keywords (Lily Hewitt, 2026-11-02:
// typing "steam" listed every Steam game, whose descriptions mention Steam, above Steam itself).
int nameRank(const QString &name, const QString &query)
{
    if (name.compare(query, Qt::CaseInsensitive) == 0)
        return 0;
    if (name.startsWith(query, Qt::CaseInsensitive))
        return 1;
    const auto at = name.indexOf(query, 0, Qt::CaseInsensitive);
    if (at < 0)
        return 4;
    for (auto from = at; from >= 0; from = name.indexOf(query, from + 1, Qt::CaseInsensitive))
        if (!name.at(from - 1).isLetterOrNumber())
            return 2;
    return 3;
}
} // namespace

void ApplicationCatalog::filter()
{
    beginResetModel();
    m_visible.clear();
    const auto terms = m_query.simplified().split(' ', Qt::SkipEmptyParts);
    const auto query = terms.join(' ');
    const bool searching = !terms.isEmpty();
    QVector<int> ranks(searching ? m_entries.size() : 0);
    for (int i = 0; i < m_entries.size(); ++i)
    {
        const auto &entry = m_entries[i];
        if (!entry.showHere || !matchesDocument(entry))
            continue;
        if (searching)
        {
            const auto searchable = entry.name + " " + entry.genericName + " " + entry.comment + " " +
                                    entry.keywords.join(' ');
            if (!std::all_of(terms.begin(), terms.end(), [&](const auto &term)
                             { return searchable.contains(term, Qt::CaseInsensitive); }))
                continue;
            ranks[i] = nameRank(entry.name, query);
        }
        m_visible.push_back(i);
    }
    // Entries are alphabetical; a stable sort keeps that order within each rank.
    if (searching)
        std::stable_sort(m_visible.begin(), m_visible.end(), [&](int a, int b)
                         { return ranks[a] < ranks[b]; });
    endResetModel();
    emit countChanged();
}
void ApplicationCatalog::refresh()
{
    if (m_busy) return;
    m_busy = true; emit stateChanged();
    auto *watcher = new QFutureWatcher<Scan>(this);
    connect(watcher, &QFutureWatcher<Scan>::finished, this, [this, watcher]
    {
        auto result = watcher->result();
        watcher->deleteLater();
        m_entries = std::move(result.entries);
        m_notice = std::move(result.notice);
        m_busy = false; m_ready = true;
        filter(); emit stateChanged(); emit refreshed();
        emit associationsChanged(); // Application names in File Exchange.
    });
    watcher->setFuture(QtConcurrent::run(scanApplications, m_directories,
        builtins(m_workspace, m_profile, m_binaryDirectory), QProcessEnvironment::systemEnvironment()));
}
const DesktopEntry *ApplicationCatalog::find(const QString &id) const
{
    for (const auto &entry : m_entries)
        if (entry.id == id) return &entry;
    return nullptr;
}
LaunchPlan ApplicationCatalog::launchPlan(const QString &id, const QStringList &documents,
                                           const QProcessEnvironment &environment) const
{
    const auto *entry = find(id);
    if (!entry || entry->hidden || !entry->showHere)
        return {{}, {}, {}, "This application is no longer available. Refresh the list."};
    if (!panelAction(*entry).isEmpty())
        return {{}, {}, {}, "This control panel opens inside the desktop and cannot open documents."};
    if (!entry->filename.isEmpty())
    {
        const auto current = readDesktopEntry(entry->filename, id, environment);
        if (current.fingerprint != entry->fingerprint)
            return {{}, {}, {}, "This application entry changed. Refresh the list before opening it."};
    }
    return planLaunch(*entry, documents, m_workspace, environment);
}
QString ApplicationCatalog::builtInAction(const QString &id) const
{
    const auto *entry = find(id);
    return entry && !entry->hidden && entry->showHere ? panelAction(*entry) : QString();
}
QString ApplicationCatalog::webBrowser() const
{
    const auto usable = [this](const QString &id)
    {
        const auto *entry = find(id);
        return entry && (entry->documentCode == 'u' || entry->documentCode == 'U') && entry->unavailable.isEmpty() &&
               entry->mimeTypes.contains("x-scheme-handler/https");
    };
    // XDG's order: the user's config folder, then the system's.
    const auto home = qEnvironmentVariable("XDG_CONFIG_HOME");
    QStringList folders{home.startsWith('/') ? home : QDir::homePath() + "/.config"};
    const auto system = qEnvironmentVariable("XDG_CONFIG_DIRS", "/etc/xdg");
    for (const auto &folder : system.split(':', Qt::SkipEmptyParts))
        if (folder.startsWith('/'))
            folders.append(folder);
    for (const auto &folder : folders)
    {
        QFile list(folder + "/mimeapps.list");
        if (!list.open(QIODevice::ReadOnly | QIODevice::Text) || list.size() > 256 * 1024)
            continue;
        bool defaults = false;
        while (!list.atEnd())
        {
            const auto line = QString::fromUtf8(list.readLine()).trimmed();
            if (line.startsWith('['))
                defaults = line == "[Default Applications]";
            else if (defaults && line.startsWith("x-scheme-handler/https="))
                for (const auto &id : line.mid(line.indexOf('=') + 1).split(';', Qt::SkipEmptyParts))
                    if (usable(id.trimmed()))
                        return id.trimmed();
        }
    }
    for (const auto &entry : m_entries)
        if (usable(entry.id))
            return entry.id;
    return {};
}
QString ApplicationCatalog::preferredApplication(const QString &path) const
{
    // A workspace desktop entry is a document, never an executable shortcut.
    if (path.endsWith(".desktop", Qt::CaseInsensitive))
        return editorId;
    const auto mime = QMimeDatabase().mimeTypeForFile(path);
    const auto preferred = m_associations.value(mime.name());
    if (const auto *entry = find(preferred); entry && entry->documentCode && entry->showHere)
        return preferred;
    if (mime.inherits("text/plain"))
        return editorId;
    return {};
}
bool ApplicationCatalog::rememberApplication(const QString &id, const QString &path, QString &error)
{
    const auto *entry = find(id);
    if (!entry || !entry->documentCode || !entry->showHere || !entry->unavailable.isEmpty())
    {
        error = "This application cannot be remembered for documents.";
        return false;
    }
    auto next = m_associations;
    next[QMimeDatabase().mimeTypeForFile(path).name()] = id;
    return saveAssociations(std::move(next), error);
}
bool ApplicationCatalog::saveAssociations(QMap<QString, QString> next, QString &error)
{
    QJsonObject types;
    for (auto it = next.begin(); it != next.end(); ++it) types[it.key()] = it.value();
    QSaveFile output(m_profile + "/associations.json");
    const auto bytes = QJsonDocument(QJsonObject{{"version", 1}, {"types", types}}).toJson();
    if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
    {
        error = "The application choice could not be saved: " + output.errorString();
        return false;
    }
    m_associations = std::move(next);
    emit associationsChanged();
    return true;
}
namespace
{
// The kinds File Exchange always lists, as 9.2.2's PC Exchange lists its common mappings.
const QStringList commonTypes{"text/plain", "application/pdf", "image/png", "image/jpeg", "image/gif",
                              "audio/mpeg", "audio/flac", "video/mp4", "text/html", "application/zip"};
}
QVariantList ApplicationCatalog::fileTypes() const
{
    QMimeDatabase mimes;
    QStringList types = commonTypes;
    for (auto it = m_associations.begin(); it != m_associations.end(); ++it)
        if (!types.contains(it.key()))
            types.append(it.key());
    QVariantList result;
    for (const auto &name : types)
    {
        const auto type = mimes.mimeTypeForName(name);
        if (!type.isValid())
            continue;
        const auto id = m_associations.value(name);
        const auto *entry = id.isEmpty() ? nullptr : find(id);
        result.append(QVariantMap{{"type", name}, {"kind", type.comment()},
                                  {"extension", type.preferredSuffix()},
                                  {"application", entry ? id : QString()},
                                  // Text with no choice opens in the editor, as preferredApplication() does.
                                  {"applicationName", entry ? entry->name : name == "text/plain" ? applicationName(editorId) : QString()}});
    }
    std::sort(result.begin(), result.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("extension").toString() < b.toMap().value("extension").toString();
    });
    return result;
}
QVariantList ApplicationCatalog::applicationsFor(const QString &name) const
{
    const auto type = QMimeDatabase().mimeTypeForName(name);
    QVariantList result;
    if (!type.isValid())
        return result;
    for (const auto &entry : m_entries)
    {
        if (entry.hidden || !entry.showHere || !entry.documentCode || !entry.unavailable.isEmpty())
            continue;
        const bool opens = std::any_of(entry.mimeTypes.begin(), entry.mimeTypes.end(),
                                       [&](const QString &mime) { return type.inherits(mime); });
        if (opens)
            result.append(QVariantMap{{"id", entry.id}, {"name", entry.name}, {"icon", entry.icon}});
    }
    std::sort(result.begin(), result.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("name").toString().localeAwareCompare(b.toMap().value("name").toString()) < 0;
    });
    return result;
}
bool ApplicationCatalog::setFileTypeApplication(const QString &name, const QString &id)
{
    if (!QMimeDatabase().mimeTypeForName(name).isValid() || name.size() > 256)
        return false;
    auto next = m_associations;
    if (id.isEmpty())
        next.remove(name);
    else
    {
        const auto *entry = find(id);
        if (!entry || !entry->documentCode || !entry->showHere || !entry->unavailable.isEmpty())
            return false;
        next[name] = id;
    }
    QString error;
    return saveAssociations(std::move(next), error);
}
QVariantMap ApplicationCatalog::fileTypeFor(const QString &extension) const
{
    auto suffix = extension.trimmed();
    if (suffix.startsWith('.'))
        suffix.remove(0, 1);
    if (suffix.isEmpty() || suffix.size() > 32 || suffix.contains('/'))
        return {};
    const auto type = QMimeDatabase().mimeTypeForFile("document." + suffix, QMimeDatabase::MatchExtension);
    if (!type.isValid() || type.isDefault())
        return {};
    return {{"type", type.name()}, {"kind", type.comment()}, {"extension", suffix.toLower()}};
}
QString ApplicationCatalog::applicationName(const QString &waylandId) const
{
    const auto *entry = find(waylandId.endsWith(".desktop") ? waylandId : waylandId + ".desktop");
    return entry ? entry->name : QString();
}

QString ApplicationCatalog::applicationFile(const QString &id) const
{
    const auto *entry = find(id);
    return entry && !entry->hidden && entry->showHere ? entry->filename : QString();
}
QString ApplicationCatalog::applicationForFile(const QString &file) const
{
    const auto canonical = QFileInfo(file).canonicalFilePath();
    if (canonical.isEmpty())
        return {};
    for (const auto &entry : m_entries)
        if (!entry.filename.isEmpty() && !entry.hidden && entry.showHere &&
            QFileInfo(entry.filename).canonicalFilePath() == canonical)
            return entry.id;
    return {};
}
QString ApplicationCatalog::applicationIcon(const QString &waylandId) const
{
    const auto *entry = find(waylandId.endsWith(".desktop") ? waylandId : waylandId + ".desktop");
    return entry ? entry->icon : QString();
}
