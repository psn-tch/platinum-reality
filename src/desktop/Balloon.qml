import QtQuick

// Help ▸ Show Balloons (9.2.2's Balloon Help; Lily Hewitt's VM, 2026-12-31): a white cartoon balloon with a
// black outline and a tail pointing at the thing it describes, above and to the right of it where there is
// room. The words come from FinderPreferences.balloonText (balloon_help.cpp), this desktop's own.
Item {
    id: balloon
    objectName: "balloon-help"
    property string title: ""
    property string text: ""
    // The point the tail touches, in the parent's coordinates, and the area the balloon must stay inside.
    property point target: Qt.point(0, 0)
    property rect bounds: Qt.rect(0, 0, parent ? parent.width : 0, parent ? parent.height : 0)
    readonly property int tail: 14
    readonly property bool tailRight: target.x + width > bounds.x + bounds.width
    readonly property bool tailTop: target.y - height < bounds.y
    visible: text !== ""
    z: 100000
    width: words.width + 16
    height: words.height + 16 + tail
    x: tailRight ? target.x - width + 18 : target.x - 18
    y: tailTop ? target.y : target.y - height
    Canvas {
        id: drawing
        anchors.fill: parent
        onPaint: {
            const c = getContext("2d"); c.reset()
            const top = balloon.tailTop ? balloon.tail + 0.5 : 0.5
            const bottom = balloon.tailTop ? height - 0.5 : height - balloon.tail - 0.5
            const left = 0.5, right = width - 0.5, r = 8
            const tipX = balloon.tailRight ? width - 18 : 18
            const nearX = balloon.tailRight ? width - 30 : 30, farX = balloon.tailRight ? width - 44 : 44
            c.beginPath()
            c.moveTo(left + r, top)
            if (balloon.tailTop) { c.lineTo(Math.min(nearX, farX), top); c.lineTo(tipX, 0.5); c.lineTo(Math.max(nearX, farX), top) }
            c.lineTo(right - r, top); c.arcTo(right, top, right, top + r, r)
            c.lineTo(right, bottom - r); c.arcTo(right, bottom, right - r, bottom, r)
            if (!balloon.tailTop) { c.lineTo(Math.max(nearX, farX), bottom); c.lineTo(tipX, height - 0.5); c.lineTo(Math.min(nearX, farX), bottom) }
            c.lineTo(left + r, bottom); c.arcTo(left, bottom, left, bottom - r, r)
            c.lineTo(left, top + r); c.arcTo(left, top, left + r, top, r)
            c.closePath()
            c.fillStyle = "white"; c.fill()
            c.strokeStyle = "black"; c.lineWidth = 1; c.stroke()
        }
    }
    onWidthChanged: drawing.requestPaint()
    onHeightChanged: drawing.requestPaint()
    onTailRightChanged: drawing.requestPaint()
    onTailTopChanged: drawing.requestPaint()
    onVisibleChanged: if (visible) drawing.requestPaint()
    Text {
        id: words
        x: 8; y: (balloon.tailTop ? balloon.tail : 0) + 8
        width: Math.min(190, implicitWidth)
        wrapMode: Text.WordWrap; textFormat: Text.PlainText; font.pixelSize: 10; color: "black"
        text: balloon.title !== "" ? balloon.title + "\n\n" + balloon.text : balloon.text
    }
}
