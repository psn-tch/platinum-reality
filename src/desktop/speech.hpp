#pragma once
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

// Speech (docs/speech.md; Lily Hewitt, 2026-12-30), as 9.2.2's control panel: a voice and its rate,
// and Talking Alerts, which speak an alert that is still open after a wait. espeak-ng speaks; its
// named variants (Annie, Benjamin, …) are the voices, in the person's own language. The program is
// injectable for tests. Saved in <profile>/speech.json.
class Speech final : public QObject
{
    Q_OBJECT
    // espeak-ng is installed.
    Q_PROPERTY(bool available READ available CONSTANT)
    // [{id, name}]: "" is the language's own voice, then each named variant.
    Q_PROPERTY(QVariantList voices READ voices CONSTANT)
    Q_PROPERTY(QString voice READ voice NOTIFY changed)
    // Words per minute, 80 to 400.
    Q_PROPERTY(int rate READ rate NOTIFY changed)
    Q_PROPERTY(bool speakPhrase READ speakPhrase NOTIFY changed)
    // One of phrases(), or "next" / "random" for Next in the list / Random from the list.
    Q_PROPERTY(QString phrase READ phrase NOTIFY changed)
    Q_PROPERTY(bool speakText READ speakText NOTIFY changed)
    // Seconds an alert waits before it is spoken: 0 to 60.
    Q_PROPERTY(int wait READ wait NOTIFY changed)
    Q_PROPERTY(QStringList phrases READ phrases CONSTANT)
    Q_PROPERTY(bool speaking READ speaking NOTIFY speakingChanged)
  public:
    Speech(QString profile, QString program = "espeak-ng", QString language = {}, QObject *parent = nullptr);
    ~Speech() override;
    bool available() const;
    QVariantList voices() const { return m_voices; }
    QString voice() const { return m_voice; }
    int rate() const { return m_rate; }
    bool speakPhrase() const { return m_speakPhrase; }
    QString phrase() const { return m_phrase; }
    bool speakText() const { return m_speakText; }
    int wait() const { return m_wait; }
    QStringList phrases() const;
    bool speaking() const { return m_process.state() != QProcess::NotRunning; }
    Q_INVOKABLE void setVoice(const QString &voice);
    Q_INVOKABLE void setRate(int rate);
    Q_INVOKABLE void setTalkingAlerts(bool speakPhrase, const QString &phrase, bool speakText, int wait);
    Q_INVOKABLE void speak(const QString &text);
    // The voice's sample, as 9.2.2's speaker button.
    Q_INVOKABLE void sample();
    // What Talking Alerts would say for an alert with this text, at once.
    Q_INVOKABLE void sampleAlert();
    Q_INVOKABLE void stop();
    // An alert opened, or closed: it is spoken after the wait if it is still open then.
    Q_INVOKABLE void alertOpened(QObject *alert, const QString &text);
    Q_INVOKABLE void alertClosed(QObject *alert);
    // What an alert says: the phrase, then its text (for tests and sampleAlert).
    QString alertSpeech(const QString &text);

  signals:
    void changed();
    void speakingChanged();

  private:
    void save() const;
    QString m_profile, m_program, m_language;
    QVariantList m_voices;
    QString m_voice;
    int m_rate = 175;
    bool m_speakPhrase = true, m_speakText = true;
    QString m_phrase = "next";
    int m_wait = 10;
    int m_nextPhrase = 0;
    QProcess m_process;
    QHash<QObject *, QTimer *> m_alerts;
};
