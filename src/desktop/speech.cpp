#include "speech.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

namespace
{
constexpr int lowestRate = 80, highestRate = 400;
// 9.2.2's Talking Alerts phrases.
const QStringList alertPhrases{"Alert!", "Attention!", "Excuse me!", "Hey!", "Sorry!"};
// Variants that are espeak-ng's own tests, not voices.
const QStringList notVoices{"fast_test"};

// The person's language as espeak-ng names it (en_US.UTF-8 -> en-us), if it has a voice for it.
QString languageVoice(const QString &program, QString language)
{
    if (language.isEmpty())
        language = QLocale::system().name();
    language = language.section('.', 0, 0).section('@', 0, 0).replace('_', '-').toLower();
    QProcess list;
    list.start(program, {"--voices"});
    if (!list.waitForFinished(5000))
        return "en";
    QStringList languages;
    for (const auto &line : QString::fromUtf8(list.readAllStandardOutput()).split('\n').mid(1))
    {
        const auto fields = line.simplified().split(' ');
        if (fields.size() > 1)
            languages << fields.at(1).toLower();
    }
    if (languages.contains(language))
        return language;
    const auto base = language.section('-', 0, 0);
    return languages.contains(base) ? base : QStringLiteral("en");
}
}

Speech::Speech(QString profile, QString program, QString language, QObject *parent)
    : QObject(parent), m_profile(std::move(profile)), m_program(std::move(program))
{
    m_process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    m_process.setStandardOutputFile(QProcess::nullDevice());
    connect(&m_process, &QProcess::stateChanged, this, &Speech::speakingChanged);
    if (available())
    {
        m_language = languageVoice(m_program, language);
        m_voices.append(QVariantMap{{"id", QString()}, {"name", "Standard"}});
        QProcess variants;
        variants.start(m_program, {"--voices=variant"});
        if (variants.waitForFinished(5000))
        {
            QStringList names;
            for (const auto &line : QString::fromUtf8(variants.readAllStandardOutput()).split('\n').mid(1))
            {
                const auto fields = line.simplified().split(' ');
                // Pty Language Age/Gender VoiceName File: the variant's id is its file's name.
                if (fields.size() < 5 || !fields.at(4).startsWith("!v/"))
                    continue;
                const auto id = fields.at(4).mid(3);
                static const QRegularExpression safe("^[A-Za-z0-9_-]{1,40}$");
                if (safe.match(id).hasMatch() && !notVoices.contains(id) && !names.contains(id))
                    names << id;
            }
            names.sort(Qt::CaseInsensitive);
            for (const auto &id : std::as_const(names))
                m_voices.append(QVariantMap{{"id", id}, {"name", QString(id).replace('_', ' ')}});
        }
    }
    QFile file(m_profile + "/speech.json");
    if (file.size() < 16 * 1024 && file.open(QIODevice::ReadOnly))
    {
        const auto saved = QJsonDocument::fromJson(file.readAll()).object();
        const auto voice = saved.value("voice").toString();
        for (const auto &entry : std::as_const(m_voices))
            if (entry.toMap().value("id").toString() == voice)
                m_voice = voice;
        m_rate = std::clamp(saved.value("rate").toInt(m_rate), lowestRate, highestRate);
        m_speakPhrase = saved.value("speakPhrase").toBool(m_speakPhrase);
        const auto phrase = saved.value("phrase").toString(m_phrase);
        if (phrase == "next" || phrase == "random" || alertPhrases.contains(phrase))
            m_phrase = phrase;
        m_speakText = saved.value("speakText").toBool(m_speakText);
        m_wait = std::clamp(saved.value("wait").toInt(m_wait), 0, 60);
    }
}

Speech::~Speech()
{
    m_process.disconnect(this);
    if (m_process.state() != QProcess::NotRunning)
    {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
}

bool Speech::available() const
{
    return QFileInfo(m_program).isAbsolute() ? QFileInfo(m_program).isExecutable()
                                              : !QStandardPaths::findExecutable(m_program).isEmpty();
}

QStringList Speech::phrases() const
{
    return alertPhrases;
}

void Speech::save() const
{
    const QJsonObject saved{{"voice", m_voice}, {"rate", m_rate}, {"speakPhrase", m_speakPhrase},
                            {"phrase", m_phrase}, {"speakText", m_speakText}, {"wait", m_wait}};
    QDir().mkpath(m_profile);
    QSaveFile file(m_profile + "/speech.json");
    if (file.open(QIODevice::WriteOnly))
    {
        file.write(QJsonDocument(saved).toJson());
        file.commit();
    }
}

void Speech::setVoice(const QString &voice)
{
    for (const auto &entry : std::as_const(m_voices))
        if (entry.toMap().value("id").toString() == voice && voice != m_voice)
        {
            m_voice = voice;
            save();
            emit changed();
        }
}

void Speech::setRate(int rate)
{
    rate = std::clamp(rate, lowestRate, highestRate);
    if (rate == m_rate)
        return;
    m_rate = rate;
    save();
    emit changed();
}

void Speech::setTalkingAlerts(bool speakPhrase, const QString &phrase, bool speakText, int wait)
{
    const auto chosen = phrase == "next" || phrase == "random" || alertPhrases.contains(phrase) ? phrase : m_phrase;
    wait = std::clamp(wait, 0, 60);
    if (speakPhrase == m_speakPhrase && chosen == m_phrase && speakText == m_speakText && wait == m_wait)
        return;
    m_speakPhrase = speakPhrase;
    m_phrase = chosen;
    m_speakText = speakText;
    m_wait = wait;
    save();
    emit changed();
}

void Speech::speak(const QString &text)
{
    const auto words = text.simplified().left(2000);
    if (!available() || words.isEmpty())
        return;
    stop();
    const auto voice = m_voice.isEmpty() ? m_language : m_language + "+" + m_voice;
    m_process.start(m_program, {"-v", voice, "-s", QString::number(m_rate), "--", words});
}

void Speech::sample()
{
    speak(QStringLiteral("Isn't it nice to have a computer that will talk to you?"));
}

void Speech::sampleAlert()
{
    speak(alertSpeech(QStringLiteral("This is what an alert sounds like.")));
}

void Speech::stop()
{
    if (m_process.state() != QProcess::NotRunning)
    {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
}

QString Speech::alertSpeech(const QString &text)
{
    QStringList parts;
    if (m_speakPhrase)
    {
        if (m_phrase == "next")
            parts << alertPhrases.at(m_nextPhrase++ % alertPhrases.size());
        else if (m_phrase == "random")
            parts << alertPhrases.at(QRandomGenerator::global()->bounded(alertPhrases.size()));
        else
            parts << m_phrase;
    }
    if (m_speakText && !text.simplified().isEmpty())
        parts << text.simplified();
    return parts.join(' ');
}

void Speech::alertOpened(QObject *alert, const QString &text)
{
    if (!alert || (!m_speakPhrase && !m_speakText) || !available())
        return;
    alertClosed(alert);
    auto *timer = new QTimer(this);
    timer->setSingleShot(true);
    timer->setInterval(m_wait * 1000);
    m_alerts.insert(alert, timer);
    connect(alert, &QObject::destroyed, this, [this, alert] { alertClosed(alert); });
    connect(timer, &QTimer::timeout, this, [this, alert, text] {
        if (auto *timer = m_alerts.take(alert))
            timer->deleteLater();
        speak(alertSpeech(text));
    });
    timer->start();
}

void Speech::alertClosed(QObject *alert)
{
    if (auto *timer = m_alerts.take(alert))
    {
        timer->stop();
        timer->deleteLater();
    }
}
