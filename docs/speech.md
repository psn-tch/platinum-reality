# Speech

**Apple menu ▸ Control Panels ▸ Speech**, as 9.2.2's Speech control panel (Lily Hewitt asked on
2026-12-30; laid out from the reference VM captures `build/artifacts/sammy-922-reference-20261230/
panel-speech-voice.png` and `panel-speech-alerts.png`). espeak-ng speaks (an optional dependency:
without it the panel says so and nothing is spoken).

- **Voice**: Standard (espeak-ng's voice for the person's language, from the locale) or one of its
  named variants (Annie, Benjamin, Mr Serious, …), as 9.2.2 named its voices. **Rate** from Slower
  to Faster (80 to 400 words a minute). The speaker button, and choosing a voice or rate, says
  9.2.2's sample: “Isn't it nice to have a computer that will talk to you?”
- **Talking Alerts**: an alert still open after **Wait before speaking** (0 to 60 seconds) is
  spoken: **Speak the phrase** (Alert!, Attention!, Excuse me!, Hey!, Sorry!, Next in the list or
  Random from the list) and **Speak the alert text**. Both are on, Next in the list, after 10
  seconds, as 9.2.2 shipped. An alert closed before the wait is over is not spoken. The alerts are
  every Platinum alert that sounds the alert sound (ShellDialog's `alertSound`); their text is
  every line shown in them, not their buttons.
- Saved in `<profile>/speech.json`.

Not here: 9.2.2's Listening, Feedback and Speakable Items, which need speech recognition, and its
Edit phrase list.

Tests (`tests/desktop_tests.cpp`, over a stand-in espeak-ng, so no test speaks aloud):
`speechSpeaksTheVoiceAndTalkingAlerts` (voices, the sample, the phrase order, a closed alert, the
saved choices, no espeak-ng) and `speechPanelAndATalkingAlert` (the panel, and Forget Network
spoken with its text).
