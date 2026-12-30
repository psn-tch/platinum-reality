import QtQuick
import QtQuick.Controls

// Speech, a panel of the Control Panels window, laid out as 9.2.2's (captured in the reference VM,
// 2026-12-30): an Options pop-up over one page at a time. Voice chooses the voice and its rate, with
// the speaker button to hear it; Talking Alerts speaks an alert that is still open after a wait (a
// phrase, the alert's text, or both). 9.2.2's Listening, Feedback and Speakable Items need speech
// recognition, which this computer doesn't have, so they are left out (docs/speech.md).
Item {
    id: panel
    required property var speech
    objectName: "speech-panel"
    readonly property string panelId: "speech"
    readonly property string title: "Speech"
    readonly property string glyph: "speaker"
    // Set by the Control Panels window: it, and whether this panel is the one on screen.
    property var host: null
    property bool shown: false
    readonly property bool opened: shown
    width: parent ? parent.width : 540
    implicitHeight: body.implicitHeight
    function edit() { if (host) host.show(panelId) }
    onShownChanged: if (!shown && speech) speech.stop()
    property string page: "voice"
    readonly property bool ready: Boolean(speech) && speech.available
    // Wait before speaking: 9.2.2's slider, 0 to 60 seconds with these marks.
    readonly property var waitSteps: [0, 1, 2, 3, 5, 7, 10, 15, 20, 30, 45, 60]
    readonly property var waitLabels: ["0", "", "2", "", "5", "", "10", "", "", "30", "", "60"]
    function nearest(steps, value) {
        let best = 0
        for (let i = 0; i < steps.length; ++i)
            if (Math.abs(steps[i] - value) < Math.abs(steps[best] - value)) best = i
        return best
    }
    function setAlerts(change) {
        const next = Object.assign({speakPhrase: speech.speakPhrase, phrase: speech.phrase,
                                    speakText: speech.speakText, wait: speech.wait}, change)
        speech.setTalkingAlerts(next.speakPhrase, next.phrase, next.speakText, next.wait)
    }
    // 9.2.2's speaker button: a small square button with a loudspeaker.
    component SpeakerButton: Rectangle {
        signal clicked()
        width: 22; height: 20; radius: 3
        color: tap.pressed ? "#999" : "#ddd"; border.color: panel.ready ? "#333" : "#999"
        StripGlyph { anchors.centerIn: parent; width: 16; height: 16; kind: "sound" }
        MouseArea { id: tap; anchors.fill: parent; enabled: panel.ready; onClicked: parent.clicked() }
    }
    Column {
        id: body
        width: Math.min(parent.width, 540)
        spacing: 10
        Row {
            spacing: 8
            Text { text: "Options:"; font.pixelSize: 12; font.bold: true; textFormat: Text.PlainText
                   anchors.verticalCenter: parent.verticalCenter }
            PlatinumPopup {
                objectName: "speech-options"
                width: 150
                choices: [{name: "Voice", value: "voice"}, {name: "Talking Alerts", value: "alerts"}]
                current: panel.page
                onChosen: (value) => panel.page = value
            }
        }
        PlatinumGroup {
            width: parent.width
            // Voice: the voice, its rate, and the speaker button to hear it.
            Column {
                visible: panel.page === "voice"
                width: parent.width
                spacing: 12
                Row {
                    spacing: 8
                    Text { width: 50; horizontalAlignment: Text.AlignRight; text: "Voice:"; font.pixelSize: 12
                           textFormat: Text.PlainText; anchors.verticalCenter: parent.verticalCenter }
                    PlatinumPopup {
                        objectName: "speech-voice"
                        width: 200
                        enabled: panel.ready
                        choices: (panel.speech ? panel.speech.voices : []).map(function(v) { return {name: v.name, value: v.id} })
                        current: panel.speech ? panel.speech.voice : ""
                        onChosen: (value) => { panel.speech.setVoice(value); panel.speech.sample() }
                    }
                    SpeakerButton { objectName: "speech-voice-sample"; anchors.verticalCenter: parent.verticalCenter
                                    onClicked: panel.speech.sample() }
                }
                Row {
                    spacing: 8
                    Text { width: 50; horizontalAlignment: Text.AlignRight; text: "Rate:"; font.pixelSize: 12
                           textFormat: Text.PlainText; y: 4 }
                    PlatinumSlider {
                        objectName: "speech-rate"
                        width: 220; from: 80; to: 400; stepSize: 1
                        enabled: panel.ready
                        tickCount: 7; lowLabel: "Slower"; highLabel: "Faster"
                        value: panel.speech ? panel.speech.rate : 175
                        onCommitted: function(value) { panel.speech.setRate(Math.round(value)); panel.speech.sample() }
                    }
                }
            }
            // Talking Alerts: what is said, and how long an alert waits before it is said.
            Column {
                visible: panel.page === "alerts"
                width: parent.width
                spacing: 10
                Text {
                    width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 12; textFormat: Text.PlainText
                    text: "The Talking Alerts option allows alerts to be announced by speaking a phrase and/or the alert text."
                }
                Row {
                    spacing: 6
                    PlatinumCheckBox {
                        objectName: "speech-alert-phrase"
                        text: "Speak the phrase:"
                        enabled: panel.ready
                        checked: Boolean(panel.speech) && panel.speech.speakPhrase
                        onToggled: panel.setAlerts({speakPhrase: checked})
                    }
                    PlatinumPopup {
                        objectName: "speech-alert-phrase-choice"
                        width: 170
                        enabled: panel.ready && Boolean(panel.speech) && panel.speech.speakPhrase
                        choices: (panel.speech ? panel.speech.phrases : []).map(function(p) { return {name: p, value: p} })
                                 .concat([{name: "Next in the list", value: "next"}, {name: "Random from the list", value: "random"}])
                        current: panel.speech ? panel.speech.phrase : "next"
                        onChosen: (value) => panel.setAlerts({phrase: value})
                    }
                }
                PlatinumCheckBox {
                    objectName: "speech-alert-text"
                    text: "Speak the alert text"
                    enabled: panel.ready
                    checked: Boolean(panel.speech) && panel.speech.speakText
                    onToggled: panel.setAlerts({speakText: checked})
                }
                Row {
                    spacing: 8
                    Text { text: "Wait before speaking:"; font.pixelSize: 12; textFormat: Text.PlainText; y: 4 }
                    PlatinumSlider {
                        objectName: "speech-alert-wait"
                        width: 200; from: 0; to: panel.waitSteps.length - 1; stepSize: 1; snapMode: Slider.SnapAlways
                        enabled: panel.ready && Boolean(panel.speech) && (panel.speech.speakPhrase || panel.speech.speakText)
                        tickCount: panel.waitSteps.length; tickLabels: panel.waitLabels
                        value: panel.nearest(panel.waitSteps, panel.speech ? panel.speech.wait : 10)
                        onCommitted: function(value) { panel.setAlerts({wait: panel.waitSteps[Math.round(value)]}) }
                    }
                    Text { text: "Seconds"; font.pixelSize: 11; textFormat: Text.PlainText; y: 28 }
                    SpeakerButton { objectName: "speech-alert-sample"; onClicked: panel.speech.sampleAlert() }
                }
            }
        }
        Text {
            objectName: "speech-message"
            visible: !panel.ready
            width: parent.width; wrapMode: Text.Wrap; font.pixelSize: 11; textFormat: Text.PlainText; color: "#333"
            text: "Speech needs espeak-ng, which is not installed. Install it with the App Store."
        }
    }
}
