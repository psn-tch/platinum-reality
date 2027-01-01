#include "menu_shortcuts.hpp"
#include <QAction>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <utility>

namespace
{
struct Command
{
    const char *id, *menu, *title, *sequence;
};
// In menu order. The 9.2.2 Finder's keys (Lily Hewitt's VM, 2026-12-31) where it had the command;
// the rest are this desktop's own (Open in Terminal, Show Hidden Files, the Finder's Go menu).
constexpr Command commandTable[] = {
    {"file.new-folder", "File", "New Folder", "Meta+N"},
    {"file.open", "File", "Open", "Meta+O"},
    {"file.print", "File", "Print", "Meta+P"},
    {"file.move-to-trash", "File", "Move To Trash", "Meta+Backspace"},
    {"file.close-window", "File", "Close Window", "Meta+W"},
    {"file.get-info", "File", "Get Info", "Meta+I"},
    {"file.duplicate", "File", "Duplicate", "Meta+D"},
    {"file.make-alias", "File", "Make Alias", "Meta+M"},
    {"file.add-to-favorites", "File", "Add To Favorites", "Meta+T"},
    {"file.put-away", "File", "Put Away", "Meta+Y"},
    {"file.encrypt", "File", "Encrypt", ""},
    {"file.find", "File", "Find", "Meta+F"},
    {"file.search-internet", "File", "Search Internet", "Meta+H"},
    {"file.show-original", "File", "Show Original", "Meta+R"},
    {"file.page-setup", "File", "Page Setup", ""},
    {"file.print-window", "File", "Print Window", ""},
    {"file.open-with", "File", "Open With", ""},
    {"file.rename", "File", "Rename", "F2"},
    {"file.add-to-launcher", "File", "Add To Launcher", ""},
    {"file.new-text-file", "File", "New Text File", ""},
    {"file.open-in-terminal", "File", "Open in Terminal", "Meta+Alt+T"},
    {"edit.undo", "Edit", "Undo", "Meta+Z"},
    {"edit.cut", "Edit", "Cut", "Meta+X"},
    {"edit.copy", "Edit", "Copy", "Meta+C"},
    {"edit.paste", "Edit", "Paste", "Meta+V"},
    {"edit.clear", "Edit", "Clear", ""},
    {"edit.select-all", "Edit", "Select All", "Meta+A"},
    {"edit.show-clipboard", "Edit", "Show Clipboard", ""},
    {"edit.preferences", "Edit", "Preferences", ""},
    {"edit.copy-path", "Edit", "Copy Path", "Meta+Alt+C"},
    {"view.as-icons", "View", "as Icons", ""},
    {"view.as-buttons", "View", "as Buttons", ""},
    {"view.as-list", "View", "as List", ""},
    {"view.clean-up", "View", "Clean Up", ""},
    {"view.view-options", "View", "View Options", "Meta+J"},
    {"view.show-hidden", "View", "Show Hidden Files", "Meta+Shift+."},
    {"go.home", "Go", "Home Disk", "Meta+Shift+H"},
    {"go.back", "Go", "Back", "Meta+["},
    {"go.forward", "Go", "Forward", "Meta+]"},
    {"go.desktop", "Go", "Desktop", "Meta+Shift+D"},
    {"go.to-folder", "Go", "Go to Folder", "Meta+Shift+G"},
    {"window.open-parent", "Window", "Open Parent", "Meta+Up"},
    {"window.open-new", "Window", "Open in New Window", "Meta+Alt+O"},
    {"special.empty-trash", "Special", "Empty Trash", "Meta+Shift+Backspace"},
    {"special.eject", "Special", "Eject", "Meta+E"},
    {"special.erase-disk", "Special", "Erase Disk", ""},
    {"special.sleep", "Special", "Sleep", ""},
    {"special.restart", "Special", "Restart", ""},
    {"special.shut-down", "Special", "Shut Down", ""},
    {"special.log-out", "Special", "Log Out", ""},
    {"help.help-center", "Help", "Help Center", ""},
    {"help.show-balloons", "Help", "Show Balloons", ""},
    {"help.mac-help", "Help", "Mac Help", "Meta+?"},
};
// Keys the desktop keeps for itself, whatever the menus say.
constexpr std::pair<const char *, const char *> reserved[] = {
    {"Meta+Tab", "switching applications"},       {"Meta+Shift+Tab", "switching applications"},
    {"Alt+Tab", "switching workspaces"},          {"Alt+Shift+Tab", "switching workspaces"},
    {"Meta+Q", "quitting the application in front"}, {"Alt+Q", "quitting the application in front"},
    {"Meta+Shift+3", "the screenshot keys"},      {"Meta+#", "the screenshot keys"},
    {"Meta+Shift+4", "the screenshot keys"},      {"Meta+$", "the screenshot keys"},
    {"Meta+Shift+P", "the screenshot keys"},      {"Meta+Shift+S", "the screenshot keys"},
    {"Meta+Ctrl+S", "showing the Control Strip"}, {"Ctrl+Alt+L", "locking the screen"},
    {"Ctrl+Alt+Esc", "freeing a captured pointer"}, {"Meta+Alt+Esc", "Force Quit"},
    {"Alt+D", "the Applications window"},         {"F10", "the menus from the keyboard"},
    {"Meta+Alt+Space", "switching keyboard layouts"},
};
const Command *find(const QString &id)
{
    for (const auto &command : commandTable)
        if (id == QLatin1String(command.id))
            return &command;
    return nullptr;
}
QString normal(const QString &sequence)
{
    return QKeySequence(sequence, QKeySequence::PortableText).toString(QKeySequence::PortableText);
}
} // namespace

MenuShortcuts::MenuShortcuts(QString profile, QObject *parent)
    : QObject(parent), m_profile(QDir(profile).absolutePath())
{
    load();
    // Another process (the desktop, a Finder window) can change the file: atomic saves replace it,
    // so the folder is watched as well as the file.
    if (QFileInfo(m_profile).isDir())
        m_watcher.addPath(m_profile);
    const auto reload = [this]
    {
        const auto before = m_custom;
        load();
        if (before != m_custom)
        {
            ++m_revision;
            for (const auto &[action, id] : m_bound)
                apply(action, id);
            emit changed();
        }
    };
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, reload);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, reload);
}
void MenuShortcuts::load()
{
    m_custom.clear();
    const QString path = m_profile + "/menu-shortcuts.json";
    QFile input(path);
    if (QFileInfo(path).isSymLink() || !input.open(QIODevice::ReadOnly) || input.size() > 64 * 1024)
        return;
    const auto object = QJsonDocument::fromJson(input.read(64 * 1024 + 1)).object();
    if (object.value("version").toInt() != 1)
        return;
    const auto shortcuts = object.value("shortcuts").toObject();
    for (auto it = shortcuts.begin(); it != shortcuts.end(); ++it)
        if (find(it.key()) && it.value().isString() &&
            (it.value().toString().isEmpty() || acceptable(it.value().toString())))
            m_custom.insert(it.key(), it.value().toString().isEmpty() ? QString() : normal(it.value().toString()));
    if (!m_watcher.files().contains(path))
        m_watcher.addPath(path);
}
bool MenuShortcuts::save(const QHash<QString, QString> &custom)
{
    QJsonObject shortcuts;
    for (auto it = custom.begin(); it != custom.end(); ++it)
        shortcuts.insert(it.key(), it.value());
    const auto bytes = QJsonDocument(QJsonObject{{"version", 1}, {"shortcuts", shortcuts}}).toJson();
    QSaveFile file(m_profile + "/menu-shortcuts.json");
    if (!QDir().mkpath(m_profile) || QFileInfo(file.fileName()).isSymLink() || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit())
    {
        emit errorOccurred("Menu Shortcuts could not be saved.");
        return false;
    }
    m_custom = custom;
    ++m_revision;
    for (const auto &[action, id] : m_bound)
        apply(action, id);
    emit changed();
    return true;
}
QVariantList MenuShortcuts::commands() const
{
    QVariantList list;
    for (const auto &command : commandTable)
    {
        const QString id = command.id;
        list.append(QVariantMap{{"id", id},
                                {"menu", command.menu},
                                {"title", command.title},
                                {"sequence", sequence(id)},
                                {"label", label(id)},
                                {"defaultLabel", glyphs(command.sequence)},
                                {"custom", m_custom.contains(id)}});
    }
    return list;
}
QString MenuShortcuts::sequence(const QString &id) const
{
    const auto *command = find(id);
    if (!command)
        return {};
    return m_custom.contains(id) ? m_custom.value(id) : normal(command->sequence);
}
QString MenuShortcuts::label(const QString &id) const
{
    return glyphs(sequence(id));
}
QString MenuShortcuts::conflict(const QString &id, const QString &sequence) const
{
    const auto wanted = normal(sequence);
    if (wanted.isEmpty())
        return {};
    for (const auto &[key, use] : reserved)
        if (normal(key) == wanted)
            return QString(use);
    for (const auto &command : commandTable)
        if (id != QLatin1String(command.id) && this->sequence(command.id) == wanted)
            return QString("%1 ▸ %2").arg(command.menu, command.title);
    return {};
}
bool MenuShortcuts::set(const QString &id, const QString &sequence)
{
    if (!find(id) || (!sequence.isEmpty() && (!acceptable(sequence) || !conflict(id, sequence).isEmpty())))
        return false;
    auto custom = m_custom;
    const auto wanted = sequence.isEmpty() ? QString() : normal(sequence);
    if (wanted == normal(find(id)->sequence))
        custom.remove(id);
    else
        custom.insert(id, wanted);
    return custom == m_custom || save(custom);
}
void MenuShortcuts::reset(const QString &id)
{
    if (!m_custom.contains(id))
        return;
    auto custom = m_custom;
    custom.remove(id);
    save(custom);
}
void MenuShortcuts::resetAll()
{
    if (!m_custom.isEmpty())
        save({});
}
bool MenuShortcuts::acceptable(const QString &sequence)
{
    const QKeySequence keys(sequence, QKeySequence::PortableText);
    if (keys.count() != 1 || keys[0].key() == Qt::Key_unknown)
        return false;
    // A menu key needs Command, Control or Option, so typing a name never runs one; function keys
    // may stand alone (F2 renames).
    const auto modifiers = keys[0].keyboardModifiers();
    const int key = keys[0].key();
    return (modifiers & (Qt::MetaModifier | Qt::ControlModifier | Qt::AltModifier)) ||
           (key >= Qt::Key_F1 && key <= Qt::Key_F35);
}
QString MenuShortcuts::glyphs(const QString &sequence)
{
    const QKeySequence keys(sequence, QKeySequence::PortableText);
    if (keys.isEmpty())
        return {};
    const auto modifiers = keys[0].keyboardModifiers();
    QString text;
    if (modifiers & Qt::ControlModifier)
        text += QStringLiteral("⌃");
    if (modifiers & Qt::AltModifier)
        text += QStringLiteral("⌥");
    if (modifiers & Qt::ShiftModifier)
        text += QStringLiteral("⇧");
    if (modifiers & Qt::MetaModifier)
        text += QStringLiteral("⌘");
    static const QHash<int, QString> names = {
        {Qt::Key_Backspace, "⌫"}, {Qt::Key_Delete, "⌦"}, {Qt::Key_Return, "↩"}, {Qt::Key_Enter, "⌤"},
        {Qt::Key_Escape, "⎋"},    {Qt::Key_Tab, "⇥"},    {Qt::Key_Left, "←"},   {Qt::Key_Right, "→"},
        {Qt::Key_Up, "↑"},        {Qt::Key_Down, "↓"},   {Qt::Key_Home, "↖"},   {Qt::Key_End, "↘"},
        {Qt::Key_PageUp, "⇞"},    {Qt::Key_PageDown, "⇟"}, {Qt::Key_Space, "Space"},
    };
    const int key = keys[0].key();
    text += names.contains(key) ? names.value(key) : QKeySequence(key).toString(QKeySequence::NativeText);
    return text;
}
QString MenuShortcuts::fromKeyEvent(int key, int modifiers)
{
    if (key == Qt::Key_Shift || key == Qt::Key_Control || key == Qt::Key_Meta || key == Qt::Key_Alt ||
        key == Qt::Key_Super_L || key == Qt::Key_Super_R || key == Qt::Key_AltGr || key == Qt::Key_unknown || key == 0)
        return {};
    auto keyboard = Qt::KeyboardModifiers(modifiers) & (Qt::MetaModifier | Qt::ControlModifier | Qt::AltModifier |
                                                         Qt::ShiftModifier);
    // A shifted symbol is its own key ("?" is Shift-/): Shift is already in it.
    if (key > Qt::Key_Space && key < Qt::Key_A && !(key >= Qt::Key_0 && key <= Qt::Key_9))
        keyboard.setFlag(Qt::ShiftModifier, false);
    if (key >= Qt::Key_BracketLeft && key <= Qt::Key_AsciiTilde && !(key >= Qt::Key_A && key <= Qt::Key_Z))
        keyboard.setFlag(Qt::ShiftModifier, false);
    return QKeySequence(QKeyCombination(keyboard, Qt::Key(key))).toString(QKeySequence::PortableText);
}
void MenuShortcuts::setSuspended(bool suspended)
{
    if (suspended == m_suspended)
        return;
    m_suspended = suspended;
    for (const auto &[action, id] : m_bound)
        apply(action, id);
}
void MenuShortcuts::apply(QAction *action, const QString &id) const
{
    QList<QKeySequence> keys;
    const QKeySequence wanted(m_suspended ? QString() : sequence(id), QKeySequence::PortableText);
    if (!wanted.isEmpty())
    {
        keys.push_back(wanted);
        // Control as well as Command, as setClassicShortcuts does: nested hosts keep Super.
        auto modifiers = wanted[0].keyboardModifiers();
        if ((modifiers & Qt::MetaModifier) && !(modifiers & Qt::ControlModifier))
        {
            modifiers.setFlag(Qt::MetaModifier, false);
            modifiers.setFlag(Qt::ControlModifier);
            keys.push_back(QKeySequence(QKeyCombination(modifiers, wanted[0].key())));
        }
    }
    // Keys the window adds itself (Return opens, Delete trashes) stay after the command's own.
    for (const auto &extra : action->property("platinumExtraShortcuts").value<QList<QKeySequence>>())
        keys.push_back(extra);
    action->setShortcuts(keys);
}
void MenuShortcuts::bind(QAction *action, const QString &id)
{
    m_bound.append({action, id});
    connect(action, &QObject::destroyed, this, [this, action]
            { m_bound.removeIf([action](const auto &entry) { return entry.first == action; }); });
    apply(action, id);
}
