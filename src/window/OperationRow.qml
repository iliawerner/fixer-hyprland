import QtQuick

// One operation in the list: when, which action and how it ended on the
// first line, the beginning of its source on the second.
Item {
    id: row

    required property int index
    required property string time
    required property string action
    required property string outcome
    required property string firstLine

    property bool selected: false
    property string outcomeText: ""
    property color outcomeColor: theme.foreground
    property string emptyText: ""       // shown instead of a first line when there is no source
    signal clicked()

    readonly property real gap: Math.round(theme.cellWidth)
    readonly property real pad: Math.round(theme.lineHeight / 6)

    width: ListView.view ? ListView.view.width : 0
    height: theme.lineHeight * 2 + pad * 2

    Rectangle {
        anchors.fill: parent
        color: row.selected ? theme.selection : "transparent"
    }
    // The cursor: a bar at the start of the selected row.
    Rectangle {
        visible: row.selected
        anchors.left: parent.left
        width: Math.max(2, Math.round(theme.cellWidth / 3))
        height: parent.height
        color: theme.accent
    }

    Mono {
        id: timeText
        anchors.left: parent.left
        anchors.leftMargin: row.gap * 1.5
        y: row.pad
        text: row.time
        color: row.selected ? theme.selectionText : theme.dim
    }
    Mono {
        id: outcomeLabel
        objectName: "rowOutcome"
        anchors.right: parent.right
        anchors.rightMargin: row.gap
        y: row.pad
        text: row.outcomeText
        color: row.selected ? theme.selectionText : row.outcomeColor
    }
    Mono {
        objectName: "rowAction"
        anchors.left: timeText.right
        anchors.leftMargin: row.gap
        anchors.right: outcomeLabel.left
        anchors.rightMargin: row.gap
        y: row.pad
        text: row.action
        color: row.selected ? theme.selectionText : theme.bright
    }
    Mono {
        objectName: "rowFirstLine"
        anchors.left: parent.left
        anchors.leftMargin: row.gap * 1.5
        anchors.right: parent.right
        anchors.rightMargin: row.gap
        y: row.pad + theme.lineHeight
        text: row.firstLine.length > 0 ? row.firstLine : row.emptyText
        color: row.selected ? theme.selectionText : theme.dim
        opacity: row.selected ? 0.8 : 1
    }

    MouseArea {
        anchors.fill: parent
        onClicked: row.clicked()
    }
}
