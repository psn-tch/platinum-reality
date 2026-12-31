#include "print_service.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPageLayout>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryFile>

namespace
{
// Page Setup's papers, with CUPS's media names.
const QList<QPair<QString, QString>> paperTable = {
    {"US Letter", "Letter"}, {"US Legal", "Legal"}, {"A4", "A4"}, {"A5", "A5"}, {"B5", "B5"}, {"Tabloid", "Tabloid"}};
QPageSize pageSize(const QString &paper)
{
    if (paper == "US Legal")
        return QPageSize(QPageSize::Legal);
    if (paper == "A4")
        return QPageSize(QPageSize::A4);
    if (paper == "A5")
        return QPageSize(QPageSize::A5);
    if (paper == "B5")
        return QPageSize(QPageSize::B5);
    if (paper == "Tabloid")
        return QPageSize(QPageSize::Tabloid);
    return QPageSize(QPageSize::Letter);
}
} // namespace

PrintService::PrintService(QString profile, QObject *printers, QString lp, QObject *parent)
    : QObject(parent), m_profile(QDir(profile).absolutePath()), m_lp(std::move(lp)), m_printers(printers)
{
    m_paper = QLocale::system().measurementSystem() == QLocale::ImperialUSSystem ? "US Letter" : "A4";
    if (m_printers)
        connect(m_printers, SIGNAL(changed()), this, SIGNAL(changed()));
    QFile input(m_profile + "/page-setup.json");
    if (QFileInfo(input.fileName()).isSymLink() || !input.open(QIODevice::ReadOnly) || input.size() > 1024)
        return;
    const auto object = QJsonDocument::fromJson(input.read(1025)).object();
    if (object.value("version").toInt() != 1)
        return;
    const auto paper = object.value("paper").toString(), orientation = object.value("orientation").toString();
    const int scale = object.value("scale").toInt();
    if (papers().contains(paper))
        m_paper = paper;
    if (orientation == "portrait" || orientation == "landscape")
        m_orientation = orientation;
    if (scale >= 25 && scale <= 400)
        m_scale = scale;
}
bool PrintService::available() const
{
    return !QStandardPaths::findExecutable(m_lp).isEmpty() && m_printers &&
           !m_printers->property("printers").toList().isEmpty();
}
QStringList PrintService::papers() const
{
    QStringList names;
    for (const auto &[name, media] : paperTable)
        names.append(name);
    return names;
}
bool PrintService::setPageSetup(const QString &paper, const QString &orientation, int scale)
{
    if (!papers().contains(paper) || (orientation != "portrait" && orientation != "landscape") || scale < 25 || scale > 400)
    {
        emit errorOccurred("Those Page Setup choices aren't available.");
        return false;
    }
    const auto bytes = QJsonDocument(QJsonObject{{"version", 1}, {"paper", paper}, {"orientation", orientation}, {"scale", scale}}).toJson();
    QSaveFile file(m_profile + "/page-setup.json");
    if (!QDir().mkpath(m_profile) || QFileInfo(file.fileName()).isSymLink() || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit())
    {
        emit errorOccurred("Page Setup could not be saved.");
        return false;
    }
    m_paper = paper;
    m_orientation = orientation;
    m_scale = scale;
    emit changed();
    return true;
}
QStringList PrintService::options() const
{
    QString media = "Letter";
    for (const auto &[name, cups] : paperTable)
        if (name == m_paper)
            media = cups;
    // IPP orientation-requested: 3 portrait, 4 landscape.
    return {"-o", "media=" + media, "-o", m_orientation == "landscape" ? "orientation-requested=4" : "orientation-requested=3",
            "-o", "scaling=" + QString::number(m_scale)};
}
bool PrintService::printFiles(const QStringList &paths)
{
    if (!available())
    {
        emit errorOccurred("There is no printer to print to. Choose one in the Control Strip's Printer Selector.");
        return false;
    }
    QStringList files;
    for (const auto &path : paths)
    {
        const QFileInfo info(path);
        if (!info.isFile() || !info.isReadable())
        {
            emit errorOccurred(QString("“%1” can't be printed.").arg(info.fileName()));
            return false;
        }
        files.append(info.absoluteFilePath());
    }
    if (files.isEmpty())
        return false;
    for (const auto &file : files)
        run(options() + QStringList{"-t", QFileInfo(file).fileName(), "--", file}, QFileInfo(file).fileName());
    return true;
}
bool PrintService::printListing(const QString &title, const QString &summary, const QVariantList &rows)
{
    if (!available())
    {
        emit errorOccurred("There is no printer to print to. Choose one in the Control Strip's Printer Selector.");
        return false;
    }
    auto *pdf = new QTemporaryFile(QDir::tempPath() + "/platinum-print-XXXXXX.pdf", this);
    pdf->setAutoRemove(false);
    if (!pdf->open())
    {
        delete pdf;
        emit errorOccurred("The page could not be prepared for printing.");
        return false;
    }
    const QString path = pdf->fileName();
    pdf->close();
    delete pdf;
    {
        QPdfWriter writer(path);
        writer.setTitle(title);
        writer.setResolution(72);
        writer.setPageLayout(QPageLayout(pageSize(m_paper),
                                         m_orientation == "landscape" ? QPageLayout::Landscape : QPageLayout::Portrait,
                                         QMarginsF(36, 36, 36, 36), QPageLayout::Point));
        QPainter painter(&writer);
        const auto page = writer.pageLayout().paintRectPixels(72);
        painter.scale(m_scale / 100.0, m_scale / 100.0);
        const int width = int(page.width() * 100.0 / m_scale), height = int(page.height() * 100.0 / m_scale);
        QFont font("Geneva");
        font.setPixelSize(10);
        QFont bold = font;
        bold.setBold(true);
        const QFontMetrics metrics(font);
        const int line = metrics.height() + 4;
        // Name, Date Modified, Size and Kind, as a Finder list's columns.
        const int columns[] = {0, int(width * 0.42), int(width * 0.68), int(width * 0.8)};
        int y = 0;
        const auto header = [&]
        {
            painter.setFont(bold);
            painter.drawText(QRect(0, y, width, line), Qt::AlignHCenter, title);
            y += line;
            painter.setFont(font);
            painter.drawText(QRect(0, y, width, line), Qt::AlignHCenter, summary);
            y += line + 4;
            painter.setFont(bold);
            const QStringList names{"Name", "Date Modified", "Size", "Kind"};
            for (int i = 0; i < 4; ++i)
                painter.drawText(columns[i], y + metrics.ascent(), names[i]);
            y += line;
            painter.drawLine(0, y - 3, width, y - 3);
            painter.setFont(font);
        };
        header();
        for (const auto &value : rows)
        {
            if (y + line > height)
            {
                writer.newPage();
                y = 0;
                header();
            }
            const auto row = value.toMap();
            const QStringList cells{row.value("name").toString(), row.value("modified").toString(),
                                    row.value("size").toString(), row.value("kind").toString()};
            for (int i = 0; i < 4; ++i)
            {
                const int end = i < 3 ? columns[i + 1] - 8 : width;
                painter.drawText(columns[i], y + metrics.ascent(), metrics.elidedText(cells[i], Qt::ElideMiddle, end - columns[i]));
            }
            y += line;
        }
    }
    run(options() + QStringList{"-t", title, "--", path}, title, path);
    return true;
}
void PrintService::run(const QStringList &arguments, const QString &title, const QString &cleanup)
{
    auto *process = new QProcess(this);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::finished, this, [this, process, title, cleanup](int code, QProcess::ExitStatus status)
            {
        if (!cleanup.isEmpty())
            QFile::remove(cleanup);
        if (status == QProcess::NormalExit && code == 0)
            emit printed(title);
        else
            emit errorOccurred(QString("“%1” could not be printed.").arg(title));
        process->deleteLater(); });
    connect(process, &QProcess::errorOccurred, this, [this, process, title, cleanup](QProcess::ProcessError error)
            {
        if (error != QProcess::FailedToStart)
            return;
        if (!cleanup.isEmpty())
            QFile::remove(cleanup);
        emit errorOccurred(QString("“%1” could not be printed.").arg(title));
        process->deleteLater(); });
    process->start(m_lp, arguments);
}
