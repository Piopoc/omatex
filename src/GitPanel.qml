import QtQuick
import QtQuick.Controls

// Git commands that fit the repository's state, best first. Choosing one
// types it into the terminal for the writer to read, finish and run.
Popup {
    id: panel
    objectName: "gitPanel"

    property var commands: []
    property var summary: ({})
    property int currentIndex: 0
    property real textScale: 1
    property string fontFamily: "IBM Plex Mono"
    property color panelColor: "#1c1c1c"
    property color textColor: "#eeeeee"
    property color mutedColor: "#909191"
    property color highlightColor: "#428bca"
    property color highlightTextColor: "#ffffff"
    property int containerWidth: 1280
    property int containerHeight: 820

    signal chosen(string command, int caretBack)

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    // "main → origin/main · ↑2 ↓1 · 3 staged, 1 changed"
    function describe(state) {
        if (!state || !state.isRepo)
            return qsTr("Not a git repository");
        var parts = [];
        var head = state.branch ? state.branch : qsTr("detached HEAD");
        parts.push(state.upstream ? head + " → " + state.upstream : head);
        if (state.ahead > 0 || state.behind > 0)
            parts.push("↑" + state.ahead + " ↓" + state.behind);
        var changes = [];
        if (state.conflicts > 0)
            changes.push(qsTr("%n in conflict", "", state.conflicts));
        if (state.staged > 0)
            changes.push(qsTr("%n staged", "", state.staged));
        if (state.unstaged > 0)
            changes.push(qsTr("%n changed", "", state.unstaged));
        if (state.untracked > 0)
            changes.push(qsTr("%n new", "", state.untracked));
        parts.push(changes.length > 0 ? changes.join(", ") : qsTr("clean"));
        return parts.join("  ·  ");
    }

    function move(step) {
        if (commands.length === 0)
            return;
        currentIndex = (currentIndex + step + commands.length) % commands.length;
        list.positionViewAtIndex(currentIndex, ListView.Contain);
    }

    function choose(index) {
        if (index < 0 || index >= commands.length)
            return;
        var command = commands[index];
        close();
        chosen(command.command, command.caretBack);
    }

    onCommandsChanged: currentIndex = Math.min(currentIndex, Math.max(0, commands.length - 1))
    onAboutToShow: currentIndex = 0
    onOpened: list.forceActiveFocus()

    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: scaledSize(18)
    width: Math.min(scaledSize(640), containerWidth - 32)
    height: Math.min(title.height + subtitle.height + scaledSize(18) + list.contentHeight
                     + topPadding + bottomPadding + hint.height + scaledSize(12),
                     containerHeight - 64)
    x: Math.round((containerWidth - width) / 2)
    y: Math.round(containerHeight * 0.18)

    background: Rectangle {
        radius: 12
        color: panel.panelColor
    }

    contentItem: Item {
        Label {
            id: title
            anchors.top: parent.top
            anchors.left: parent.left
            text: qsTr("Git")
            color: panel.textColor
            font.family: panel.fontFamily
            font.pixelSize: panel.scaledSize(18)
            font.weight: Font.DemiBold
        }

        Label {
            id: subtitle
            anchors.top: title.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.topMargin: 4
            text: panel.describe(panel.summary)
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: panel.mutedColor
            font.family: panel.fontFamily
            font.pixelSize: panel.scaledSize(12)
        }

        ListView {
            id: list
            objectName: "gitCommandList"
            anchors.top: subtitle.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: hint.top
            anchors.topMargin: panel.scaledSize(14)
            anchors.bottomMargin: panel.scaledSize(8)
            clip: true
            model: panel.commands
            currentIndex: panel.currentIndex
            boundsBehavior: Flickable.StopAtBounds

            Keys.onUpPressed: panel.move(-1)
            Keys.onDownPressed: panel.move(1)
            Keys.onReturnPressed: panel.choose(panel.currentIndex)
            Keys.onEnterPressed: panel.choose(panel.currentIndex)

            delegate: Rectangle {
                required property var modelData
                required property int index
                readonly property bool selected: index === panel.currentIndex
                width: ListView.view.width
                height: panel.scaledSize(44)
                radius: 7
                color: selected ? panel.highlightColor : "transparent"

                Text {
                    id: commandText
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.top: parent.top
                    anchors.topMargin: panel.scaledSize(5)
                    text: modelData.command
                    textFormat: Text.PlainText
                    color: parent.selected ? panel.highlightTextColor : panel.textColor
                    font.family: panel.fontFamily
                    font.pixelSize: panel.scaledSize(14)
                }

                Text {
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.top: commandText.bottom
                    anchors.topMargin: 1
                    text: modelData.description
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: parent.selected ? panel.highlightTextColor : panel.mutedColor
                    opacity: parent.selected ? 0.85 : 1
                    font.family: panel.fontFamily
                    font.pixelSize: panel.scaledSize(11)
                }

                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onEntered: panel.currentIndex = index
                    onClicked: panel.choose(index)
                }
            }
        }

        Label {
            id: hint
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            text: qsTr("Enter types the command into the terminal without running it")
            textFormat: Text.PlainText
            elide: Text.ElideRight
            color: panel.mutedColor
            opacity: 0.7
            font.family: panel.fontFamily
            font.pixelSize: panel.scaledSize(11)
        }
    }
}
