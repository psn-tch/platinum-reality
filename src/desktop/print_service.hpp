#pragma once
#include <QObject>
#include <QStringList>
#include <QVariantList>

class QProcess;

// File ▸ Print, Page Setup… and Print Desktop…, as the 9.2.2 Finder has them, through CUPS's lp to
// this user's default printer (the Control Strip's Printer Selector chooses it). Page Setup's
// paper, orientation and scale are kept in the profile's page-setup.json and go with every job.
// lp gets its arguments as a list, never through a shell, and "--" before the files, so a file
// name can't pass itself off as an option. The program is injectable for tests.
class PrintService final : public QObject
{
    Q_OBJECT
    // There is something to print to: lp is installed and CUPS lists a printer.
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(QString paper READ paper NOTIFY changed)
    Q_PROPERTY(QString orientation READ orientation NOTIFY changed)
    Q_PROPERTY(int scale READ scale NOTIFY changed)
    // Page Setup's choices, as its pop-up lists them.
    Q_PROPERTY(QStringList papers READ papers CONSTANT)
  public:
    PrintService(QString profile, QObject *printers, QString lp = "lp", QObject *parent = nullptr);
    bool available() const;
    QString paper() const { return m_paper; }
    QString orientation() const { return m_orientation; }
    int scale() const { return m_scale; }
    QStringList papers() const;
    // Paper from papers(), "portrait" or "landscape", 25-400 percent.
    Q_INVOKABLE bool setPageSetup(const QString &paper, const QString &orientation, int scale);
    // Documents (regular, readable files) to the default printer, one job each.
    Q_INVOKABLE bool printFiles(const QStringList &paths);
    // A Finder list as the 9.2.2 Finder prints one: the title, a count line, then each row's name,
    // date modified, size and kind ({name, modified, size, kind}).
    Q_INVOKABLE bool printListing(const QString &title, const QString &summary, const QVariantList &rows);
    // The arguments lp gets before "--" (for tests).
    QStringList options() const;

  signals:
    void changed();
    void printed(QString title);
    void errorOccurred(QString message);

  private:
    void run(const QStringList &arguments, const QString &title, const QString &cleanup = {});
    QString m_profile, m_lp;
    QObject *m_printers;
    QString m_paper, m_orientation = "portrait";
    int m_scale = 100;
};
