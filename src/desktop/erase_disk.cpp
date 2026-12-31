#include "erase_disk.hpp"
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

EraseDisk::EraseDisk(QString helper, QStringList elevate, QObject *parent)
    : QObject(parent), m_helper(std::move(helper)), m_elevate(std::move(elevate))
{
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("PYTHONPATH");
    environment.remove("PYTHONHOME");
    environment.insert("PYTHONDONTWRITEBYTECODE", "1");
    for (auto *process : {&m_describe, &m_erase})
    {
        process->setProcessEnvironment(environment);
        process->setStandardErrorFile(QProcess::nullDevice());
        connect(process, &QProcess::readyReadStandardOutput, this, [this, process] { read(process); });
        connect(process, &QProcess::finished, this,
                [this, process](int code, QProcess::ExitStatus status) { finished(process, code, status); });
    }
}

EraseDisk::~EraseDisk()
{
    for (auto *process : {&m_describe, &m_erase})
        if (process->state() != QProcess::NotRunning)
        {
            process->disconnect(this);
            process->kill();
            process->waitForFinished(2000);
        }
}

bool EraseDisk::available() const
{
    return QFileInfo(m_helper).isFile();
}

// JSON lines as they come: the erase reports each step while it works.
void EraseDisk::read(QProcess *process)
{
    while (process->canReadLine())
    {
        const auto message = QJsonDocument::fromJson(process->readLine()).object();
        if (message.isEmpty())
            continue;
        m_reported = true;
        if (message.contains("error"))
            m_error = message.value("error").toString();
        if (message.contains("progress"))
            m_progress = message.value("progress").toString();
        if (message.contains("disk"))
            m_disk = message.value("disk").toObject().toVariantMap();
        if (message.contains("done"))
            m_done = message.value("done").toObject().value("device").toString();
        emit changed();
    }
}

void EraseDisk::finished(QProcess *process, int code, QProcess::ExitStatus status)
{
    read(process);
    if (process == &m_erase)
    {
        // pkexec: 126 is a dismissed password box (nothing to say), 127 no way to ask at all.
        if (!m_reported && status == QProcess::NormalExit && code == 127)
            m_error = tr("No password box could be shown, so the disk was not erased.");
        else if (!m_reported && (status != QProcess::NormalExit || code != 126))
            m_error = tr("The disk could not be erased.");
        m_progress.clear();
    }
    else if (!m_reported)
        m_error = tr("The disk could not be read.");
    emit changed();
    if (process == &m_describe)
        emit described();
    else if (!m_done.isEmpty() && m_error.isEmpty())
        emit erased(m_done);
}

void EraseDisk::describe(const QString &mountPoint)
{
    if (describing() || erasing() || !available() || mountPoint.isEmpty())
        return;
    m_disk.clear();
    m_error.clear();
    m_reported = false;
    m_describe.start("/usr/bin/python3", {"-I", m_helper, "describe", mountPoint});
    emit changed();
}

void EraseDisk::erase(const QString &format, const QString &name)
{
    const auto device = m_disk.value("device").toString();
    if (describing() || erasing() || !available() || device.isEmpty() || !m_disk.value("refusal").toString().isEmpty())
        return;
    m_error.clear();
    m_done.clear();
    m_progress = tr("Waiting for the administrator's password…");
    m_reported = false;
    const QStringList arguments{m_helper, "erase", device, format, name};
    if (m_elevate.isEmpty())
        m_erase.start("/usr/bin/python3", QStringList{"-I"} + arguments);
    else
        m_erase.start(m_elevate.first(), m_elevate.mid(1) + arguments);
    emit changed();
}
