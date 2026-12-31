#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include "print_service.hpp"
#include "document_service.hpp"
#include "finder/file_operations.hpp"
#include "manager.hpp"
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusReply>
#include <QFileInfo>
#include <QTimer>

DesktopDocumentService::DesktopDocumentService(NativeManager *manager)
    : QObject(manager), m_manager(manager)
{
    auto bus = QDBusConnection::sessionBus();
    m_registered = bus.registerService("org.frankenstein.Desktop");
    if (m_registered && !bus.registerObject("/Desktop", this, QDBusConnection::ExportAllSlots))
    {
        bus.unregisterService("org.frankenstein.Desktop");
        m_registered = false;
    }
    if (!m_registered)
        qWarning("The private Finder document bridge is unavailable.");
}
DesktopDocumentService::~DesktopDocumentService()
{
    if (!m_registered)
        return;
    auto bus = QDBusConnection::sessionBus();
    bus.unregisterObject("/Desktop");
    bus.unregisterService("org.frankenstein.Desktop");
}
uint DesktopDocumentService::ownedPeerPid(const QString &binary) const
{
    if (!calledFromDBus() || !connection().interface())
        return 0;
    const QDBusReply<uint> pid = connection().interface()->servicePid(message().service());
    if (!pid.isValid() || !pid.value())
        return 0;
    // app_id and well-known bus names are self-reported. Verify the live bus
    // peer's executable against the owned Finder binary instead.
    const auto expected =
        QFileInfo(QCoreApplication::applicationDirPath() + '/' + binary).canonicalFilePath();
    const auto actual = QFileInfo(QString("/proc/%1/exe").arg(pid.value())).symLinkTarget();
    return !expected.isEmpty() && actual == expected ? pid.value() : 0;
}
bool DesktopDocumentService::OpenDocument(QString path, bool chooseApplication)
{
    if (!ownedPeerPid("frankenstein-finder"))
        return false;
    if (!m_manager->readableDocument(path))
        return false;
    m_manager->requestOpenDocument(path, chooseApplication);
    return true;
}
bool DesktopDocumentService::EndSession(QString command)
{
    static const QStringList commands{"log-out", "sleep", "restart", "shut-down"};
    if (!ownedPeerPid("frankenstein-finder") || !commands.contains(command))
        return false;
    if (command != "log-out" && !m_manager->powerAvailable())
        return false;
    // After this reply: ending the session closes the Finder's own windows.
    QTimer::singleShot(0, m_manager, [manager = m_manager, command]
    {
        if (command == "log-out")
            manager->quitSession("Log Out from the Finder");
        else if (command == "sleep")
            manager->sleepComputer();
        else if (command == "restart")
            manager->restartComputer();
        else
            manager->shutDownComputer();
    });
    return true;
}
bool DesktopDocumentService::OpenSherlock()
{
    if (!ownedPeerPid("frankenstein-finder"))
        return false;
    QTimer::singleShot(0, m_manager, [manager = m_manager] { emit manager->controlPanelRequested("sherlock"); });
    return true;
}
bool DesktopDocumentService::FinderCommand(QString command)
{
    if (!ownedPeerPid("frankenstein-finder") || !QStringList{"search-internet", "page-setup", "help", "finder-preferences"}.contains(command))
        return false;
    QTimer::singleShot(0, m_manager, [manager = m_manager, command] { emit manager->controlPanelRequested(command); });
    return true;
}
bool DesktopDocumentService::PrintFiles(QStringList paths)
{
    if (!ownedPeerPid("frankenstein-finder") || paths.isEmpty() || paths.size() > 64)
        return false;
    FileOperations operations(m_manager->workspace(), FinderPlaces::trashFor(m_manager->profileDirectory()), FinderPlaces::volumes);
    for (const auto &path : paths)
        if (!operations.readableFile(path))
            return false;
    auto *printing = qobject_cast<PrintService *>(m_manager->printing());
    return printing && printing->printFiles(paths);
}
bool DesktopDocumentService::PrintListing(QString title, QString summary, QString rows)
{
    if (!ownedPeerPid("frankenstein-finder") || title.size() > 1024 || summary.size() > 1024 || rows.size() > 4 * 1024 * 1024)
        return false;
    const auto array = QJsonDocument::fromJson(rows.toUtf8()).array();
    if (array.size() > 10000)
        return false;
    QVariantList list;
    for (const auto &row : array)
    {
        const auto object = row.toObject();
        list.append(QVariantMap{{"name", object.value("name").toString().left(1024)},
                                {"modified", object.value("modified").toString().left(64)},
                                {"size", object.value("size").toString().left(64)},
                                {"kind", object.value("kind").toString().left(256)}});
    }
    auto *printing = qobject_cast<PrintService *>(m_manager->printing());
    return printing && printing->printListing(title, summary, list);
}
bool DesktopDocumentService::PowerAvailable()
{
    return ownedPeerPid("frankenstein-finder") && m_manager->powerAvailable();
}
bool DesktopDocumentService::DropFiles(QStringList paths, QString token)
{
    const auto pid = ownedPeerPid("frankenstein-drop-receiver");
    return pid && m_manager->receiveDesktopDrop(pid, std::move(paths), std::move(token));
}
bool DesktopDocumentService::SetPopUpWindow(uint surfaceId, bool popUp)
{
    const auto pid = ownedPeerPid("frankenstein-finder");
    return pid && m_manager->popUpForSurface(pid, surfaceId, popUp ? 1 : 0);
}
bool DesktopDocumentService::IsPopUpWindow(uint surfaceId)
{
    const auto pid = ownedPeerPid("frankenstein-finder");
    return pid && m_manager->popUpForSurface(pid, surfaceId, -1);
}
