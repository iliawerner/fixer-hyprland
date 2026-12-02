import QtQuick

// A framed area with its title on the frame, like a pane of a terminal
// program. What is put inside goes into the area within the frame.
Item {
    id: pane

    property string title: ""
    property string info: ""            // on the frame, at the far end
    property color infoColor: theme.dim
    property bool focused: false
    default property alias content: inside.data

    readonly property real gap: Math.round(theme.cellWidth)

    Rectangle {
        anchors.fill: parent
        anchors.topMargin: Math.floor(theme.lineHeight / 2)
        color: "transparent"
        radius: theme.radius
        border.width: theme.borderWidth
        border.color: pane.focused ? theme.accent : theme.border
    }

    // Each label covers the piece of frame it sits on.
    Rectangle {
        visible: titleText.text.length > 0
        anchors.fill: titleText
        anchors.leftMargin: -pane.gap / 2
        anchors.rightMargin: -pane.gap / 2
        color: theme.background
    }
    Mono {
        id: titleText
        objectName: "paneTitle"
        anchors.left: parent.left
        anchors.leftMargin: pane.gap * 2
        width: Math.max(0, Math.min(implicitWidth, pane.width - pane.gap * 5 - infoText.width))
        text: pane.title
        color: pane.focused ? theme.accent : theme.dim
    }
    Rectangle {
        visible: infoText.text.length > 0
        anchors.fill: infoText
        anchors.leftMargin: -pane.gap / 2
        anchors.rightMargin: -pane.gap / 2
        color: theme.background
    }
    Mono {
        id: infoText
        objectName: "paneInfo"
        anchors.right: parent.right
        anchors.rightMargin: pane.gap * 2
        width: Math.max(0, Math.min(implicitWidth, pane.width / 2))
        text: pane.info
        color: pane.infoColor
    }

    Item {
        id: inside
        anchors.fill: parent
        anchors.topMargin: theme.lineHeight + Math.round(theme.lineHeight / 6)
        anchors.leftMargin: theme.borderWidth + pane.gap
        anchors.rightMargin: theme.borderWidth + pane.gap
        anchors.bottomMargin: theme.borderWidth + Math.round(theme.lineHeight / 3)
        clip: true
    }
}
