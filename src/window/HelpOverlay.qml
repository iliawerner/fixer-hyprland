import QtQuick

// Every key of the window and every file Fixer reads, over the whole window.
// Both lists come from the program, so a key changed in window.json shows
// here as it is.
Rectangle {
    id: help

    color: theme.background

    // This overlay is not inside the window's mirrored item, so it mirrors
    // itself for right-to-left languages.
    LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
    LayoutMirroring.childrenInherit: true

    function scrollPages(pages) {
        const limit = Math.max(0, flick.contentHeight - flick.height)
        const step = Math.max(theme.lineHeight, flick.height - theme.lineHeight * 2)
        flick.contentY = Math.max(0, Math.min(limit, flick.contentY + pages * step))
    }

    readonly property real keyColumn: Math.round(theme.cellWidth * 18)

    // A click that is not on anything must not reach the window underneath.
    MouseArea {
        anchors.fill: parent
    }

    Pane {
        anchors.fill: parent
        anchors.margins: Math.round(theme.cellWidth)
        title: qsTr("keys")
        info: "fixer " + backend.version
        focused: true

        Flickable {
            id: flick
            anchors.fill: parent
            contentWidth: width
            contentHeight: column.height
            boundsBehavior: Flickable.StopAtBounds
            clip: true

            Column {
                id: column
                width: flick.width

                Repeater {
                    model: backend.commands
                    Item {
                        required property var modelData
                        width: column.width
                        height: theme.lineHeight
                        Mono {
                            anchors.left: parent.left
                            width: help.keyColumn
                            text: modelData.keys.length > 0 ? modelData.keys : "—"
                            color: modelData.keys.length > 0 ? theme.accent : theme.dim
                        }
                        Mono {
                            anchors.left: parent.left
                            anchors.leftMargin: help.keyColumn + Math.round(theme.cellWidth)
                            anchors.right: parent.right
                            text: qsTr(modelData.description)
                        }
                    }
                }
                // The keys that are not settings.
                Repeater {
                    model: [
                        { keys: "Ctrl+C", description: qsTr("Copy the text selected with the mouse") },
                        { keys: "Esc", description: qsTr("Leave a question, the key prompt or this list") },
                        { keys: "y, n", description: qsTr("Answer a question") },
                    ]
                    Item {
                        required property var modelData
                        width: column.width
                        height: theme.lineHeight
                        Mono {
                            anchors.left: parent.left
                            width: help.keyColumn
                            text: modelData.keys
                            color: theme.accent
                        }
                        Mono {
                            anchors.left: parent.left
                            anchors.leftMargin: help.keyColumn + Math.round(theme.cellWidth)
                            anchors.right: parent.right
                            text: modelData.description
                        }
                    }
                }

                Item {
                    width: 1
                    height: theme.lineHeight
                }
                Mono {
                    text: qsTr("files")
                    color: theme.dim
                }
                Repeater {
                    model: backend.files
                    Item {
                        required property var modelData
                        width: column.width
                        height: theme.lineHeight
                        Mono {
                            anchors.left: parent.left
                            width: help.keyColumn
                            text: qsTr(modelData.label)
                            color: theme.accent
                        }
                        Mono {
                            anchors.left: parent.left
                            anchors.leftMargin: help.keyColumn + Math.round(theme.cellWidth)
                            anchors.right: parent.right
                            text: modelData.path
                            elide: Text.ElideMiddle
                        }
                    }
                }

                Item {
                    width: 1
                    height: theme.lineHeight
                }
                Text {
                    width: column.width
                    text: qsTr("The keys above the line of Ctrl+C, every color and the font are lines in window.json; the words are lines in a file under texts; the layout is the files under window files. Run fixer config in a terminal to see all of it.")
                    color: theme.dim
                    font.family: theme.fontFamily
                    font.pixelSize: theme.fontSize
                    textFormat: Text.PlainText
                    renderType: Text.NativeRendering
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
