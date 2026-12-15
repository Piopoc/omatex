import QtQuick
import QMLTermWidget 2.0

// A shell in the saved file's folder, under the text. Only the app loads
// this, through a Loader, so nothing else needs the terminal module.
Item {
    id: pane

    property string workingDirectory
    property string fontFamily: "monospace"
    property int fontPixelSize: 14
    property color pageColor: "#101010"
    property color borderColor: "#303030"
    readonly property bool hasFocus: terminal.activeFocus

    // The shell exited; the pane has nothing left to show.
    signal finished()

    function giveFocus() {
        terminal.forceActiveFocus();
    }

    // Types a command at the prompt without running it, so it can be read
    // and finished first, and steps the caret back into it: into the
    // quotes of a commit message.
    function type(command, caretBack) {
        session.sendText(command);
        for (var i = 0; i < caretBack; ++i)
            session.sendText("\x1b[D");
        terminal.forceActiveFocus();
    }

    Rectangle {
        anchors.fill: parent
        color: pane.pageColor
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: pane.borderColor
    }

    QMLTermWidget {
        id: terminal
        objectName: "terminal"
        anchors.fill: parent
        anchors.topMargin: 8
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.bottomMargin: 4
        font.family: pane.fontFamily
        font.pixelSize: pane.fontPixelSize
        // Written from the Omarchy theme's foot colours by the backend.
        colorScheme: "Omarchy"
        session: QMLTermSession {
            id: session
            initialWorkingDirectory: pane.workingDirectory
            onFinished: pane.finished()
        }
        Component.onCompleted: session.startShellProgram()
    }
}
