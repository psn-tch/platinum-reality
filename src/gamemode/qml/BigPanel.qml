import QtQuick

// A raised Platinum panel at Game Mode's size: the #ddd face with a white top-left edge and the
// two-step (#aaa, #777) bottom-right shadow of 9.2.2's buttons and windows, every line `u` wide.
Rectangle {
    property real u: 2
    readonly property int line: Math.max(1, Math.round(u))
    color: "#ddd"
    border.color: "black"; border.width: line
    radius: 0
    Rectangle { x: parent.line; y: parent.line; width: parent.width - 2 * parent.line; height: parent.line; color: "white" }
    Rectangle { x: parent.line; y: parent.line; width: parent.line; height: parent.height - 2 * parent.line; color: "white" }
    Rectangle { x: parent.line; y: parent.height - 2 * parent.line; width: parent.width - 2 * parent.line; height: parent.line; color: "#aaa" }
    Rectangle { x: parent.width - 2 * parent.line; y: parent.line; width: parent.line; height: parent.height - 2 * parent.line; color: "#aaa" }
}
