import QtQuick

// One line of text in the window's font. Always plain text: nothing this
// window shows is ever read as markup, whatever it contains.
Text {
    font.family: theme.fontFamily
    font.pixelSize: theme.fontSize
    color: theme.foreground
    textFormat: Text.PlainText
    renderType: Text.NativeRendering
    elide: Text.ElideRight
    maximumLineCount: 1
    height: theme.lineHeight
    verticalAlignment: Text.AlignVCenter
}
