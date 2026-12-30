#include "startup_disk.hpp"
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

StartupDisk::StartupDisk(QString helper, QStringList elevate, QObject *parent)
    : QObject(parent), m_helper(std::move(helper)), m_elevate(std::move(elevate))
{
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("PYTHONPATH");
    environment.remove("PYTHONHOME");
    environment.insert("PYTHONDONTWRITEBYTECODE", "1");
    for (auto *process : {&m_list, &m_set})
    {
        process->setProcessEnvironment(environment);
        process->setStandardErrorFile(QProcess::nullDevice());
        connect(process, &QProcess::finished, this,
                [this, process](int code, QProcess::ExitStatus status) { finished(process, code, status); });
    }
}

StartupDisk::~StartupDisk()
{
    for (auto *process : {&m_list, &m_set})
        if (process->state() != QProcess::NotRunning)
        {
            process->disconnect(this);
            process->kill();
            process->waitForFinished(2000);
        }
}

bool StartupDisk::available() const
{
    return QFileInfo(m_helper).isFile();
}

void StartupDisk::finished(QProcess *process, int code, QProcess::ExitStatus status)
{
    bool reported = false;
    for (const auto &line : process->readAllStandardOutput().split('\n'))
    {
        const auto message = QJsonDocument::fromJson(line).object();
        if (message.isEmpty())
            continue;
        reported = true;
        if (message.contains("error"))
            m_error = message.value("error").toString();
        if (message.contains("entries"))
            m_entries = message.value("entries").toArray().toVariantList();
    }
    if (process == &m_set)
    {
        // pkexec: 126 is a dismissed password box (nothing to say), 127 no way to ask at all.
        if (!reported && status == QProcess::NormalExit && code == 127)
            m_error = tr("No password box could be shown, so the startup disk was not changed.");
        else if (!reported && (status != QProcess::NormalExit || code != 126))
            m_error = tr("The startup disk could not be changed.");
    }
    else if (!reported)
        m_error = tr("The boot loader's list could not be read.");
    emit changed();
}

void StartupDisk::refresh()
{
    if (m_list.state() != QProcess::NotRunning || changing() || !available())
        return;
    m_list.start("/usr/bin/python3", {"-I", m_helper, "list"});
}

void StartupDisk::setDefault(const QString &id)
{
    if (changing() || !available() || id.isEmpty())
        return;
    for (const auto &entry : std::as_const(m_entries))
        if (entry.toMap().value("id").toString() == id && entry.toMap().value("default").toBool())
            return;  // already the startup disk
    m_error.clear();
    if (m_elevate.isEmpty())
        m_set.start("/usr/bin/python3", {"-I", m_helper, "set-default", id});
    else
        m_set.start(m_elevate.first(), m_elevate.mid(1) + QStringList{m_helper, "set-default", id});
    emit changed();
}
