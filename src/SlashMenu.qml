import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material

// The list the slash opens beside the caret, and the one that completes
// \ref, \cite and \begin: an item with a note shows it on the right. The writer keeps typing in the
// editor, which steers this from its own keys, so the menu never takes focus.
Popup {
    id: menu

    property var items: []
    property int currentIndex: 0
    property real textScale: 1
    property string fontFamily: "IBM Plex Mono"
    property color panelColor: "#22221f"
    property color textColor: "#d0d0d0"
    property color mutedColor: "#909191"
    property color highlightColor: "#428bca"
    property color highlightTextColor: "#ffffff"

    signal chosen(var snippet)

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function move(step) {
        if (items.length === 0)
            return;
        currentIndex = (currentIndex + step + items.length) % items.length;
        list.positionViewAtIndex(currentIndex, ListView.Contain);
    }

    function chooseCurrent() {
        if (currentIndex >= 0 && currentIndex < items.length)
            chosen(items[currentIndex]);
    }

    onItemsChanged: currentIndex = Math.min(currentIndex, Math.max(0, items.length - 1))

    width: scaledSize(320)
    height: Math.min(scaledSize(300), list.contentHeight + topPadding + bottomPadding)
    modal: false
    focus: false
    padding: 6
    closePolicy: Popup.CloseOnPressOutside
    Material.elevation: 8

    background: Rectangle {
        radius: 9
        color: menu.panelColor
    }

    contentItem: ListView {
        id: list
        objectName: "slashMenuList"
        clip: true
        model: menu.items
        currentIndex: menu.currentIndex
        boundsBehavior: Flickable.StopAtBounds

        delegate: Rectangle {
            required property var modelData
            required property int index
            width: ListView.view.width
            height: menu.scaledSize(30)
            radius: 6
            color: index === menu.currentIndex ? menu.highlightColor : "transparent"

            Text {
                id: itemLabel
                anchors.left: parent.left
                anchors.leftMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, parent.width * 0.6)
                elide: Text.ElideRight
                text: modelData.label
                textFormat: Text.PlainText
                color: index === menu.currentIndex ? menu.highlightTextColor : menu.textColor
                font.family: menu.fontFamily
                font.pixelSize: menu.scaledSize(14)
            }

            Text {
                anchors.left: itemLabel.right
                anchors.leftMargin: 12
                anchors.right: parent.right
                anchors.rightMargin: 10
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                elide: Text.ElideRight
                text: modelData.note !== undefined ? modelData.note : "/" + modelData.trigger
                textFormat: Text.PlainText
                color: index === menu.currentIndex ? menu.highlightTextColor : menu.mutedColor
                font.family: menu.fontFamily
                font.pixelSize: menu.scaledSize(12)
            }

            MouseArea {
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onEntered: menu.currentIndex = index
                onClicked: menu.chosen(modelData)
            }
        }
    }
}
