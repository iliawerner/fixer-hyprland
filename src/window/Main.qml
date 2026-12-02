import QtQuick
import QtQuick.Window

// The window of Fixer: the operations in history, the source and result of
// the selected one, and the state of the Gemini key.
//
// It looks like a terminal program on purpose: one monospace font, the
// colors of the Omarchy theme, panes with their titles on the frame, the keys
// on the bottom line. Layout and keys live here; everything that decides or
// can fail lives in the four objects the program hands over:
//
//   theme       colors, font, sizes          (Omarchy's theme and window.json)
//   translator  the language                 (Omarchy's language and the catalogs)
//   history     the list and the selection   (the history folder)
//   backend     the key, the actions, what each command does
//
// This file is yours to change: `fixer open --eject` copies it and its
// neighbours to ~/.config/fixer/window, and Fixer then shows that copy.
Window {
    id: win

    width: initialWidth
    height: initialHeight
    minimumWidth: Math.round(cw * 44)
    minimumHeight: lh * 14
    visible: true
    title: "Fixer"
    color: theme.background

    readonly property real cw: theme.cellWidth
    readonly property int lh: theme.lineHeight
    readonly property var op: history.current          // the selected operation; empty when there is none
    readonly property bool hasOp: op.id !== undefined
    readonly property bool wide: width >= cw * 96

    // "" for the list, "help" for the keys, "key" while the API key is
    // typed, "confirm" while a deletion waits for its answer.
    property string mode: ""
    // The operation the delete question is about. It is the one deleted,
    // whatever is selected when the answer comes.
    property string pendingDeleteId: ""
    // Which text the scroll keys move.
    property string textFocus: "result"
    property bool noticeShown: false
    property int spinnerFrame: 0
    readonly property string spinner: ["|", "/", "-", "\\"][spinnerFrame]

    // Coming back to the window is when a changed rounding would be noticed,
    // and when a night may have passed since the times were written.
    onActiveChanged: {
        if (active) {
            theme.refreshRounding()
            history.checkDay()
        }
    }
    onModeChanged: {
        if (mode === "key") {
            keyInput.forceActiveFocus()
        } else {
            keyInput.text = ""
            root.forceActiveFocus()
        }
        if (mode !== "confirm")
            pendingDeleteId = ""
    }

    // ---- Words and colors for how an operation ended -------------------------

    function outcomeLabel(outcome) {
        switch (outcome) {
        case "running": return qsTr("running")
        case "pasted": return qsTr("pasted")
        case "copied": return qsTr("on clipboard")
        case "kept": return qsTr("in history")
        case "done": return qsTr("done")
        case "failed": return qsTr("failed")
        case "cancelled": return qsTr("cancelled")
        case "interrupted": return qsTr("interrupted")
        }
        return outcome
    }
    function outcomeColor(outcome) {
        switch (outcome) {
        case "running": return theme.accent
        case "pasted":
        case "done": return theme.ok
        case "copied":
        case "kept":
        case "interrupted": return theme.warning
        case "failed": return theme.error
        }
        return theme.dim
    }

    // ---- The status line's words ----------------------------------------------
    //
    // A word about the key here; when something is wrong with it, the whole
    // sentence is one of backend.problems, on the lines below.

    function keyText() {
        if (backend.keyBusy || backend.keyState === "checking")
            return qsTr("key: checking…")
        if (backend.keyState === "missing")
            return qsTr("no Gemini key — press %1").arg(keyOf("set_key"))
        if (backend.keyState === "unavailable")
            return qsTr("key: cannot be read")
        const where = backend.keyState === "environment" ? "GEMINI_API_KEY" : qsTr("keyring")
        if (backend.keyError.length > 0)
            return qsTr("key: %1").arg(where) + ", " + qsTr("failed its test")
        const tested = backend.keyModels >= 0 ? ", " + qsTr("%n models", "", backend.keyModels) : ""
        return qsTr("key: %1").arg(where) + tested
    }
    function keyColor() {
        if (backend.keyBusy || backend.keyState === "checking")
            return theme.dim
        if (backend.keyState === "missing" || backend.keyState === "unavailable" || backend.keyError.length > 0)
            return theme.error
        return backend.keyModels >= 0 ? theme.ok : theme.foreground
    }
    function actionsText() {
        let text = qsTr("%n actions", "", backend.actionCount)
        if (backend.enabledActionCount !== backend.actionCount)
            text += ", " + qsTr("%1 on").arg(backend.enabledActionCount)
        if (backend.actionProblemCount > 0)
            text += ", " + qsTr("%n with mistakes", "", backend.actionProblemCount)
        return text
    }
    function countText() {
        if (!history.loaded)
            return qsTr("reading history…")
        if (history.total > history.count)
            return qsTr("newest %1 of %2").arg(history.count).arg(history.total)
        return qsTr("%n operations", "", history.count)
    }
    function aboutText() {
        if (!hasOp)
            return ""
        const parts = [op.action, op.time, op.model, op.windowClass]
        if (op.isRetry)
            parts.push(qsTr("a retry"))
        return parts.filter(part => part.length > 0).join("  ·  ")
    }

    // ---- Keys -----------------------------------------------------------------

    // The key sequences of a command, from window.json.
    function keysOf(command) {
        const keys = backend.keys[command]
        return keys === undefined ? [] : keys
    }
    // The key a hint shows for a command.
    function keyOf(command) {
        return backend.keys[command] === undefined ? "" : backend.keyLabel(command)
    }
    function focusedPane() {
        return win.textFocus === "source" && sourcePane.visible ? sourcePane : resultPane
    }
    function scroll(pages) {
        if (win.mode === "help")
            help.scrollPages(pages)
        else
            focusedPane().scrollPages(pages)
    }
    function askKey() {
        if (!backend.keyBusy)
            win.mode = "key"
    }
    function askDelete() {
        if (win.hasOp && backend.canRemove()) {
            win.mode = "confirm"
            win.pendingDeleteId = win.op.id
        }
    }
    function answerDelete(yes) {
        const id = win.pendingDeleteId
        win.mode = ""
        if (yes && id.length > 0)
            backend.remove(id)
    }
    function copySelection() {
        // A selection in one pane clears the other's, and a pane that is
        // hidden has none, so what is copied is the selection that is seen.
        const selected = resultPane.selectedText.length > 0 ? resultPane.selectedText
            : sourcePane.visible ? sourcePane.selectedText : ""
        if (selected.length > 0)
            backend.copyText(selected)
        else
            backend.copyResult()
    }
    function leave() {
        if (win.mode !== "") {
            win.mode = ""
        } else {
            sourcePane.clearSelection()
            resultPane.clearSelection()
        }
    }

    // The commands work in the list; quitting and the keys overlay also from
    // the overlay. While the key is typed, letters are letters; while a
    // question waits, only its answers work. No two shortcuts are ever enabled
    // with the same key: Qt would then run neither. The backend sees to it for
    // the commands (backend.keys never holds a key twice, and never Esc or
    // Ctrl+C); the modes see to it for y and n.
    readonly property bool listKeys: mode === ""
    readonly property bool overlayKeys: mode === "" || mode === "help"

    Shortcut { sequences: win.keysOf("quit"); context: Qt.ApplicationShortcut; enabled: win.overlayKeys; onActivated: Qt.quit() }
    Shortcut { sequences: win.keysOf("help"); context: Qt.ApplicationShortcut; enabled: win.overlayKeys; onActivated: win.mode = win.mode === "help" ? "" : "help" }
    Shortcut { sequences: win.keysOf("scroll_down"); context: Qt.ApplicationShortcut; enabled: win.overlayKeys; onActivated: win.scroll(1) }
    Shortcut { sequences: win.keysOf("scroll_up"); context: Qt.ApplicationShortcut; enabled: win.overlayKeys; onActivated: win.scroll(-1) }
    Shortcut { sequences: win.keysOf("next"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: history.move(1) }
    Shortcut { sequences: win.keysOf("previous"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: history.move(-1) }
    Shortcut { sequences: win.keysOf("first"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: history.first() }
    Shortcut { sequences: win.keysOf("last"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: history.last() }
    Shortcut { sequences: win.keysOf("switch_pane"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: win.textFocus = win.textFocus === "result" ? "source" : "result" }
    Shortcut { sequences: win.keysOf("copy_result"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.copyResult() }
    Shortcut { sequences: win.keysOf("copy_source"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.copySource() }
    Shortcut { sequences: win.keysOf("retry"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.retry() }
    Shortcut { sequences: win.keysOf("delete"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: win.askDelete() }
    Shortcut { sequences: win.keysOf("cancel_run"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.cancelRun() }
    Shortcut { sequences: win.keysOf("set_key"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: win.askKey() }
    Shortcut { sequences: win.keysOf("check_key"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.checkKey() }
    Shortcut { sequences: win.keysOf("open_actions"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.openActionsFolder() }
    Shortcut { sequences: win.keysOf("open_config"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.openConfigFolder() }
    Shortcut { sequences: win.keysOf("reload"); context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: backend.reload() }

    // These are not settings: Esc always leaves, Ctrl+C always copies, and a
    // question is answered with y or n. Only y deletes; Enter does not, so a
    // slip of the hand never does.
    Shortcut { sequence: "Escape"; context: Qt.ApplicationShortcut; onActivated: win.leave() }
    Shortcut { sequences: [StandardKey.Copy]; context: Qt.ApplicationShortcut; enabled: win.listKeys; onActivated: win.copySelection() }
    Shortcut { sequence: "Y"; context: Qt.ApplicationShortcut; enabled: win.mode === "confirm"; onActivated: win.answerDelete(true) }
    Shortcut { sequence: "N"; context: Qt.ApplicationShortcut; enabled: win.mode === "confirm"; onActivated: win.answerDelete(false) }

    // ---- What moves by itself --------------------------------------------------

    Timer {
        running: history.anyRunning && win.visible
        interval: 150
        repeat: true
        onTriggered: win.spinnerFrame = (win.spinnerFrame + 1) % 4
    }
    Timer {
        id: noticeTimer
        interval: 4000
        onTriggered: win.noticeShown = false
    }
    Connections {
        target: backend
        function onNoticeChanged() {
            win.noticeShown = backend.notice.length > 0
            noticeTimer.restart()
        }
    }
    Connections {
        target: history
        // Only when the selection really moved: a list that is scrolled
        // elsewhere stays where the user put it while files change.
        function onCurrentRowChanged() {
            if (history.currentRow >= 0)
                list.positionViewAtIndex(history.currentRow, ListView.Contain)
        }
        // A question about an operation ends when that operation is no
        // longer the selected one: nobody answers yes to what they cannot see.
        function onCurrentChanged() {
            if (win.mode === "confirm" && win.op.id !== win.pendingDeleteId)
                win.mode = ""
        }
    }

    // ---- The window --------------------------------------------------------------

    Item {
        id: root
        objectName: "root"
        anchors.fill: parent
        anchors.margins: Math.round(win.cw)
        focus: true

        // Right-to-left languages mirror the window; the translator sets the
        // application's direction.
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        // The status line: what Fixer needs to work, at a glance.
        Item {
            id: status
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            height: win.lh

            Mono {
                id: name
                anchors.left: parent.left
                text: "fixer"
                color: theme.accent
                font.bold: true
            }
            Mono {
                id: keyStatus
                objectName: "keyStatus"
                anchors.left: name.right
                anchors.leftMargin: Math.round(win.cw * 2)
                width: Math.max(0, Math.min(implicitWidth, status.width * 0.5))
                text: win.keyText()
                color: win.keyColor()
                MouseArea {
                    anchors.fill: parent
                    onClicked: win.askKey()
                }
            }
            Mono {
                id: actionsStatus
                objectName: "actionsStatus"
                anchors.left: keyStatus.right
                anchors.leftMargin: Math.round(win.cw * 2)
                anchors.right: countStatus.left
                anchors.rightMargin: Math.round(win.cw * 2)
                text: win.actionsText()
                color: backend.actionProblemCount > 0 ? theme.warning : theme.foreground
                MouseArea {
                    anchors.fill: parent
                    onClicked: backend.openActionsFolder()
                }
            }
            Mono {
                id: countStatus
                objectName: "countStatus"
                anchors.right: parent.right
                width: Math.max(0, Math.min(implicitWidth, status.width * 0.3))
                horizontalAlignment: Text.AlignRight
                text: win.countText()
                color: theme.dim
            }
        }

        // What is wrong, for as long as it is wrong: a mistake in the
        // settings, a catalog that cannot be read, a key that failed its
        // test. Whole sentences, wrapped, so nothing of the reason is cut.
        //
        // They take the lines the window can spare after its two lines and
        // two panes, and one line at the least: a problem nobody sees is no
        // better than one nobody reports. In a window too small for that the
        // list gives way, and the result keeps its lines.
        readonly property int problemRoom: Math.max(1, Math.min(7,
            Math.floor((height - win.lh * 4 - body.paneFloor * 2) / win.lh)))
        readonly property int problemsShown: backend.problems.length <= problemRoom
            ? Math.min(backend.problems.length, 3)
            : Math.max(1, Math.min(3, problemRoom - 1))
        readonly property bool problemsCut: backend.problems.length > problemsShown && problemRoom > problemsShown
        readonly property int problemLines: problemRoom >= problemsShown * 2 + (problemsCut ? 1 : 0) ? 2 : 1
        // No line to spare for "and N more": the one line that is shown
        // counts them itself, "1/3", so no problem goes unshown and uncounted.
        readonly property bool problemsCounted: backend.problems.length > problemsShown && !problemsCut

        Column {
            id: problems
            objectName: "problems"
            anchors.top: status.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            Repeater {
                model: backend.problems.slice(0, root.problemsShown)
                Text {
                    required property string modelData
                    required property int index
                    width: problems.width
                    text: root.problemsCounted
                        ? (index + 1) + "/" + backend.problems.length + "  " + modelData
                        : modelData
                    color: theme.warning
                    font.family: theme.fontFamily
                    font.pixelSize: theme.fontSize
                    textFormat: Text.PlainText
                    renderType: Text.NativeRendering
                    wrapMode: Text.Wrap
                    maximumLineCount: root.problemLines
                    elide: Text.ElideRight
                }
            }
            Mono {
                visible: root.problemsCut
                width: problems.width
                text: qsTr("and %n more", "", backend.problems.length - root.problemsShown)
                color: theme.warning
            }
        }

        Item {
            id: body
            anchors.top: problems.bottom
            anchors.topMargin: Math.round(win.lh / 3)
            anchors.bottom: bottomLine.top
            anchors.bottomMargin: Math.round(win.lh / 3)
            anchors.left: parent.left
            anchors.right: parent.right

            readonly property real gap: Math.round(win.cw)
            // A pane needs its title and frame and then its lines.
            readonly property real paneFloor: win.lh * 4.5
            readonly property real listSpan: win.wide
                ? Math.min(theme.listWidth * win.cw + win.cw * 3, width * 0.5)
                : width
            // Stacked, the list gives way first: the result is what the
            // window is for and keeps its lines down to the smallest window.
            // The list gets a third of the height, at least a pane's worth
            // when there is room for it beside the result, and less than
            // that, down to nothing, when there is not.
            readonly property real listDepth: win.wide
                ? height
                : Math.max(0, Math.min(Math.max(paneFloor, Math.round(height * 0.36)),
                                       height - win.lh - paneFloor - Math.round(win.lh / 3)))
            // A list too short for its title and one operation is not shown.
            readonly property bool showList: win.wide || listDepth >= win.lh * 3.5

            Pane {
                id: listPane
                objectName: "listPane"
                visible: body.showList
                anchors.top: parent.top
                anchors.left: parent.left
                width: body.listSpan
                height: body.listDepth
                title: qsTr("history")

                ListView {
                    id: list
                    objectName: "list"
                    anchors.fill: parent
                    model: history
                    currentIndex: history.currentRow
                    boundsBehavior: Flickable.StopAtBounds
                    highlightFollowsCurrentItem: false
                    keyNavigationEnabled: false
                    clip: true

                    delegate: OperationRow {
                        selected: index === history.currentRow
                        outcomeText: win.outcomeLabel(outcome) + (outcome === "running" ? " " + win.spinner : "")
                        outcomeColor: win.outcomeColor(outcome)
                        emptyText: qsTr("no selection was read")
                        onClicked: history.currentRow = index
                    }
                }

                // Before the first operation there is nothing to list: the
                // pane says what to do instead.
                Column {
                    objectName: "emptyList"
                    visible: history.loaded && history.count === 0
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    Mono {
                        width: parent.width
                        text: qsTr("No operations yet.")
                    }
                    Text {
                        width: parent.width
                        topPadding: Math.round(win.lh / 2)
                        text: backend.keyState === "missing"
                            ? qsTr("First enter the Gemini API key: press %1.").arg(win.keyOf("set_key"))
                            : qsTr("Select text in any window and press your Fixer hotkey. The result is pasted over the selection, and the operation shows up here.")
                        color: theme.dim
                        font.family: theme.fontFamily
                        font.pixelSize: theme.fontSize
                        textFormat: Text.PlainText
                        renderType: Text.NativeRendering
                        wrapMode: Text.Wrap
                    }
                }
            }

            Item {
                id: detail
                anchors.top: win.wide || !body.showList ? parent.top : listPane.bottom
                anchors.topMargin: win.wide || !body.showList ? 0 : Math.round(win.lh / 3)
                anchors.bottom: parent.bottom
                anchors.left: win.wide ? listPane.right : parent.left
                anchors.leftMargin: win.wide ? body.gap : 0
                anchors.right: parent.right

                // What the two panes share. The result keeps its floor; the
                // source takes what is left over that, and when that is not
                // enough for a pane, the result has the room to itself.
                readonly property real room: Math.max(0, height - about.height)
                readonly property bool showSource: room - body.paneFloor >= body.paneFloor
                readonly property real sourceDepth: showSource
                    ? Math.min(Math.max(body.paneFloor, Math.round(room * 0.38)), room - body.paneFloor)
                    : 0

                // The selected operation in one line.
                Mono {
                    id: about
                    objectName: "about"
                    anchors.top: parent.top
                    anchors.left: parent.left
                    anchors.leftMargin: Math.round(win.cw)
                    anchors.right: parent.right
                    text: win.aboutText()
                    color: theme.bright
                }

                TextPane {
                    id: sourcePane
                    objectName: "sourcePane"
                    visible: detail.showSource
                    anchors.top: about.bottom
                    anchors.left: parent.left
                    anchors.right: parent.right
                    height: detail.sourceDepth
                    title: qsTr("source")
                    info: win.hasOp && win.op.sourceChars > 0 ? qsTr("%n characters", "", win.op.sourceChars) : ""
                    focused: win.textFocus === "source"
                    text: win.hasOp ? win.op.source : ""
                    placeholder: win.hasOp ? qsTr("This action read no selection.") : ""
                    onSelectionStarted: resultPane.clearSelection()
                    // What cannot be seen is not selected: Ctrl+C must never
                    // copy words from a pane the window had to hide.
                    onVisibleChanged: if (!visible) clearSelection()
                    TapHandler {
                        onTapped: win.textFocus = "source"
                    }
                }
                TextPane {
                    id: resultPane
                    objectName: "resultPane"
                    anchors.top: sourcePane.visible ? sourcePane.bottom : about.bottom
                    anchors.topMargin: sourcePane.visible ? Math.round(win.lh / 6) : 0
                    anchors.bottom: parent.bottom
                    anchors.left: parent.left
                    anchors.right: parent.right
                    title: qsTr("result")
                    info: !win.hasOp ? ""
                        : win.outcomeLabel(win.op.outcome)
                          + (win.op.resultChars > 0 ? ", " + qsTr("%n characters", "", win.op.resultChars) : "")
                    infoColor: win.hasOp ? win.outcomeColor(win.op.outcome) : theme.dim
                    focused: win.textFocus === "result" || !sourcePane.visible
                    lead: win.hasOp ? win.op.error : ""
                    text: win.hasOp ? win.op.result : ""
                    placeholder: !win.hasOp ? ""
                        : win.op.running ? qsTr("Working…") : qsTr("There is no result.")
                    onSelectionStarted: sourcePane.clearSelection()
                    TapHandler {
                        onTapped: win.textFocus = "result"
                    }
                }
            }
        }

        // The bottom line: the keys, or what just happened, or a question.
        Item {
            id: bottomLine
            objectName: "bottomLine"
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            height: win.lh
            clip: true

            readonly property string showing: win.mode === "key" ? "key"
                : win.mode === "confirm" ? "confirm"
                : win.noticeShown ? "notice" : "hints"

            // The commonest first: on a narrow window the line is cut at
            // its end, and the keys are all behind ? anyway.
            Row {
                objectName: "hints"
                visible: bottomLine.showing === "hints"
                spacing: Math.round(win.cw * (win.wide ? 3 : 2))
                Hint { key: win.keyOf("copy_result"); label: qsTr("copy result"); available: win.hasOp && win.op.resultChars > 0; onClicked: backend.copyResult() }
                Hint { key: win.keyOf("copy_source"); label: qsTr("copy source"); available: win.hasOp && win.op.sourceChars > 0; onClicked: backend.copySource() }
                Hint { key: win.keyOf("retry"); label: qsTr("again"); available: win.hasOp; onClicked: backend.retry() }
                Hint { key: win.keyOf("delete"); label: qsTr("delete"); available: win.hasOp && !win.op.running; onClicked: win.askDelete() }
                Hint { key: history.anyRunning ? win.keyOf("cancel_run") : ""; label: qsTr("stop"); onClicked: backend.cancelRun() }
                Hint { key: win.keyOf("help"); label: qsTr("keys"); onClicked: win.mode = "help" }
                Hint { key: win.keyOf("quit"); label: qsTr("quit"); onClicked: Qt.quit() }
                Hint { key: win.keyOf("set_key"); label: qsTr("key"); onClicked: win.askKey() }
                Hint { key: win.keyOf("open_actions"); label: qsTr("actions"); onClicked: backend.openActionsFolder() }
            }

            Mono {
                objectName: "notice"
                visible: bottomLine.showing === "notice"
                anchors.left: parent.left
                anchors.right: parent.right
                text: backend.notice
                color: backend.noticeIsError ? theme.error : theme.accent
            }

            Mono {
                objectName: "confirm"
                visible: bottomLine.showing === "confirm"
                anchors.left: parent.left
                anchors.right: parent.right
                text: qsTr("Delete this operation? y deletes it, n keeps it.")
                color: theme.warning
            }

            // The key is typed here and shown as stars. Enter stores it in
            // the keyring and tests it; the window never keeps it.
            Item {
                visible: bottomLine.showing === "key"
                anchors.fill: parent
                Mono {
                    id: keyPrompt
                    anchors.left: parent.left
                    text: qsTr("Gemini API key:")
                    color: theme.accent
                }
                Mono {
                    id: keyHelp
                    anchors.right: parent.right
                    width: Math.max(0, Math.min(implicitWidth, parent.width * 0.4))
                    text: qsTr("Enter saves and tests it, Esc leaves")
                    color: theme.dim
                }
                TextInput {
                    id: keyInput
                    objectName: "keyInput"
                    anchors.left: keyPrompt.right
                    anchors.leftMargin: Math.round(win.cw)
                    anchors.right: keyHelp.left
                    anchors.rightMargin: Math.round(win.cw * 2)
                    height: win.lh
                    verticalAlignment: TextInput.AlignVCenter
                    clip: true
                    echoMode: TextInput.Password
                    passwordCharacter: "*"
                    inputMethodHints: Qt.ImhSensitiveData | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
                    font.family: theme.fontFamily
                    font.pixelSize: theme.fontSize
                    renderType: TextInput.NativeRendering
                    color: theme.foreground
                    selectionColor: theme.selection
                    selectedTextColor: theme.selectionText
                    cursorDelegate: Rectangle {
                        visible: keyInput.activeFocus
                        width: Math.max(2, Math.round(win.cw))
                        color: theme.accent
                    }
                    onAccepted: {
                        const typed = text
                        text = ""
                        win.mode = ""
                        backend.saveKey(typed)
                    }
                }
            }
        }
    }

    HelpOverlay {
        id: help
        objectName: "help"
        anchors.fill: parent
        visible: win.mode === "help"
    }
}
