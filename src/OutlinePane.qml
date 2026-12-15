import QtQuick
import QtQuick.Controls

// The project's sections in reading order, the chapters of \input files
// among them. A click goes to one; the one the caret is in stands out.
Item {
    id: pane
    objectName: "outlinePane"

    property var headings: []
    property string currentFile
    property int currentLine: 1
    property real textScale: 1
    property string fontFamily: "IBM Plex Mono"
    property color panelColor: "#1c1c1c"
    property color textColor: "#eeeeee"
    property color mutedColor: "#909191"
    property color accentColor: "#5584aa"
    property color borderColor: "#303030"
    // A line along the top, when the file tree sits above.
    property bool divided: false

    signal headingActivated(var heading)
    signal leaveRequested()

    // The last heading at or before the caret in the file being edited.
    readonly property int currentIndex: {
        var found = -1;
        for (var i = 0; i < headings.length; ++i) {
            if (headings[i].file === currentFile) {
                if (headings[i].line <= currentLine)
                    found = i;
                else if (found >= 0)
                    break;
            }
        }
        return found;
    }

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function giveFocus() {
        list.forceActiveFocus();
        if (list.currentIndex < 0 && headings.length > 0)
            list.currentIndex = Math.max(0, currentIndex);
    }

    onCurrentIndexChanged: if (!list.activeFocus && currentIndex >= 0) list.positionViewAtIndex(currentIndex, ListView.Contain)

    Rectangle {
        anchors.fill: parent
        color: pane.panelColor
    }

    Rectangle {
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: 1
        color: pane.borderColor
    }

    Rectangle {
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 1
        visible: pane.divided
        color: pane.borderColor
    }

    Label {
        id: header
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.topMargin: pane.scaledSize(12)
        anchors.leftMargin: 14
        anchors.rightMargin: 10
        text: qsTr("Outline")
        textFormat: Text.PlainText
        color: pane.mutedColor
        font.family: pane.fontFamily
        font.pixelSize: pane.scaledSize(12)
        font.weight: Font.DemiBold
        font.capitalization: Font.AllUppercase
    }

    Label {
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.topMargin: pane.scaledSize(10)
        anchors.leftMargin: 14
        anchors.rightMargin: 10
        visible: pane.headings.length === 0
        text: qsTr("No sections yet")
        wrapMode: Text.Wrap
        color: pane.mutedColor
        opacity: 0.7
        font.family: pane.fontFamily
        font.pixelSize: pane.scaledSize(12)
    }

    ListView {
        id: list
        objectName: "outlineList"
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.topMargin: pane.scaledSize(8)
        anchors.rightMargin: 1
        clip: true
        model: pane.headings
        currentIndex: -1
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        Keys.onReturnPressed: if (currentIndex >= 0) pane.headingActivated(pane.headings[currentIndex])
        Keys.onEnterPressed: if (currentIndex >= 0) pane.headingActivated(pane.headings[currentIndex])
        Keys.onEscapePressed: pane.leaveRequested()

        delegate: Item {
            id: row
            required property var modelData
            required property int index
            readonly property bool here: index === pane.currentIndex
            width: ListView.view.width
            height: pane.scaledSize(26)

            Rectangle {
                anchors.fill: parent
                anchors.leftMargin: 6
                anchors.rightMargin: 6
                radius: 5
                color: row.here ? Qt.alpha(pane.accentColor, 0.22)
                     : row.index === list.currentIndex && list.activeFocus ? Qt.alpha(pane.textColor, 0.08)
                     : rowHover.hovered ? Qt.alpha(pane.textColor, 0.05) : "transparent"
            }

            Text {
                anchors.left: parent.left
                anchors.leftMargin: 14 + row.modelData.level * pane.scaledSize(14)
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                text: row.modelData.title.length > 0 ? row.modelData.title : "…"
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: row.modelData.level === 0 ? pane.textColor : Qt.alpha(pane.textColor, 0.85)
                font.family: pane.fontFamily
                font.pixelSize: pane.scaledSize(row.modelData.level === 0 ? 13 : 12)
                font.weight: row.here || row.modelData.level === 0 ? Font.DemiBold : Font.Normal
            }

            HoverHandler {
                id: rowHover
                cursorShape: Qt.PointingHandCursor
            }

            TapHandler {
                onTapped: {
                    list.currentIndex = row.index;
                    pane.headingActivated(row.modelData);
                }
            }
        }
    }
}
