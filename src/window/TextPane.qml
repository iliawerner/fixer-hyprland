import QtQuick

// A pane of text that scrolls and can be selected with the mouse.
//
// The text is whatever a window held or a model answered. It is shown as
// plain text: no tag in it is rendered, nothing in it is fetched or run.
Pane {
    id: pane

    property string text: ""
    property string placeholder: ""     // shown dim when there is nothing else
    property string lead: ""            // lines above the text: an error
    property color leadColor: theme.error
    readonly property string selectedText: edit.selectedText
    readonly property bool scrollable: flick.contentHeight > flick.height + 1
    // Text was selected here. The window keeps one selection at a time, so
    // that Ctrl+C always copies the one that can be seen.
    signal selectionStarted()

    function scrollPixels(pixels) {
        const limit = Math.max(0, flick.contentHeight - flick.height)
        flick.contentY = Math.max(0, Math.min(limit, flick.contentY + pixels))
    }
    function scrollPages(pages) {
        scrollPixels(pages * Math.max(theme.lineHeight, flick.height - theme.lineHeight * 2))
    }
    function clearSelection() {
        edit.deselect()
    }

    onTextChanged: {
        flick.contentY = 0
        edit.deselect()
    }

    Flickable {
        id: flick
        anchors.fill: parent
        anchors.rightMargin: bar.width + Math.round(theme.cellWidth / 2)
        contentWidth: width
        contentHeight: column.height
        boundsBehavior: Flickable.StopAtBounds
        // A drag selects text; the wheel and the keys do the scrolling.
        interactive: false
        clip: true

        Column {
            id: column
            width: flick.width

            Text {
                objectName: "paneLead"
                visible: pane.lead.length > 0
                width: parent.width
                text: pane.lead
                color: pane.leadColor
                font.family: theme.fontFamily
                font.pixelSize: theme.fontSize
                textFormat: Text.PlainText
                renderType: Text.NativeRendering
                wrapMode: Text.Wrap
                bottomPadding: pane.text.length > 0 ? Math.round(theme.lineHeight / 2) : 0
            }
            TextEdit {
                id: edit
                objectName: "paneText"
                visible: pane.text.length > 0
                width: parent.width
                text: pane.text
                readOnly: true
                selectByMouse: true
                // The keys stay with the window: a click selects, it does
                // not move the keyboard into the text.
                activeFocusOnPress: false
                persistentSelection: true
                textFormat: TextEdit.PlainText
                renderType: TextEdit.NativeRendering
                wrapMode: TextEdit.Wrap
                font.family: theme.fontFamily
                font.pixelSize: theme.fontSize
                color: theme.foreground
                selectionColor: theme.selection
                selectedTextColor: theme.selectionText
                onSelectedTextChanged: if (selectedText.length > 0) pane.selectionStarted()
            }
            Mono {
                objectName: "panePlaceholder"
                visible: pane.text.length === 0 && pane.lead.length === 0
                width: parent.width
                text: pane.placeholder
                color: theme.dim
            }
        }
    }

    WheelHandler {
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onWheel: (event) => {
            if (event.pixelDelta.y !== 0)
                pane.scrollPixels(-event.pixelDelta.y)
            else
                pane.scrollPixels(-event.angleDelta.y / 120 * theme.lineHeight * 3)
        }
    }

    // Where in the text the view is, when the text is longer than the pane.
    Rectangle {
        id: bar
        visible: pane.scrollable
        anchors.right: parent.right
        width: Math.max(2, Math.round(theme.cellWidth / 4))
        y: flick.visibleArea.yPosition * flick.height
        height: Math.max(theme.lineHeight / 2, flick.visibleArea.heightRatio * flick.height)
        color: pane.focused ? theme.accent : theme.border
    }
}
