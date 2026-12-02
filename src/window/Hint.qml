import QtQuick

// A key and what it does, on the bottom line. It is a button too: a click
// does what the key does.
Item {
    id: hint

    property string key: ""
    property string label: ""
    property bool available: true
    signal clicked()

    // A hint the line has no room for is left out whole, not cut in half.
    readonly property bool fits: !parent || !parent.parent || x + width <= parent.parent.width

    visible: key.length > 0
    opacity: fits ? 1 : 0
    width: visible ? keyText.implicitWidth + labelText.implicitWidth + Math.round(theme.cellWidth) : 0
    height: theme.lineHeight

    Mono {
        id: keyText
        anchors.left: parent.left
        text: hint.key
        elide: Text.ElideNone
        color: hint.available ? theme.accent : theme.dim
    }
    Mono {
        id: labelText
        anchors.left: keyText.right
        anchors.leftMargin: Math.round(theme.cellWidth)
        text: hint.label
        elide: Text.ElideNone
        color: hint.available ? theme.foreground : theme.dim
    }
    MouseArea {
        anchors.fill: parent
        enabled: hint.available && hint.fits
        onClicked: hint.clicked()
    }
}
