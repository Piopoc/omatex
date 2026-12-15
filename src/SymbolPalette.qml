import QtQuick
import QtQuick.Controls
import "Symbols.js" as Symbols

// Math symbols by category, or found by name: "alpha", "freccia", "\leq".
// Choosing one writes its command at the caret, inside $…$ in the text.
Popup {
    id: chooser
    objectName: "symbolPalette"

    property int category: 0
    property int currentIndex: 0
    readonly property var symbols: Symbols.find(category, search.text)
    readonly property var current: currentIndex >= 0 && currentIndex < symbols.length ? symbols[currentIndex] : null
    readonly property var categoryNames: [qsTr("Greek"), qsTr("Relations"), qsTr("Operators"), qsTr("Arrows"),
                                          qsTr("Logic and Sets"), qsTr("Accents and Delimiters")]
    property real textScale: 1
    property string fontFamily: "IBM Plex Mono"
    property color panelColor: "#1c1c1c"
    property color textColor: "#eeeeee"
    property color mutedColor: "#909191"
    property color highlightColor: "#428bca"
    property color highlightTextColor: "#ffffff"
    property int containerWidth: 1280
    property int containerHeight: 820

    signal chosen(var symbol)

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function move(step) {
        if (symbols.length === 0)
            return;
        currentIndex = Math.max(0, Math.min(symbols.length - 1, currentIndex + step));
        grid.positionViewAtIndex(currentIndex, GridView.Contain);
    }

    function showCategory(index) {
        category = (index + categoryNames.length) % categoryNames.length;
        search.text = "";
        currentIndex = 0;
    }

    function choose(index) {
        if (index < 0 || index >= symbols.length)
            return;
        var symbol = symbols[index];
        close();
        chosen(symbol);
    }

    onSymbolsChanged: currentIndex = Math.min(currentIndex, Math.max(0, symbols.length - 1))
    onAboutToShow: {
        search.text = "";
        currentIndex = 0;
    }
    onOpened: search.forceActiveFocus()

    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    padding: scaledSize(18)
    width: Math.min(scaledSize(600), containerWidth - 32)
    height: Math.min(scaledSize(470), containerHeight - 64)
    x: Math.round((containerWidth - width) / 2)
    y: Math.round(Math.max(16, containerHeight * 0.12))

    background: Rectangle {
        radius: 12
        color: chooser.panelColor
    }

    contentItem: Item {
        Label {
            id: title
            anchors.top: parent.top
            anchors.left: parent.left
            text: qsTr("Symbols")
            color: chooser.textColor
            font.family: chooser.fontFamily
            font.pixelSize: chooser.scaledSize(18)
            font.weight: Font.DemiBold
        }

        TextField {
            id: search
            objectName: "symbolSearch"
            anchors.top: title.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.topMargin: chooser.scaledSize(10)
            placeholderText: qsTr("Search symbols")
            color: chooser.textColor
            font.family: chooser.fontFamily
            font.pixelSize: chooser.scaledSize(14)
            onTextChanged: chooser.currentIndex = 0

            Keys.onUpPressed: chooser.move(-grid.columns)
            Keys.onDownPressed: chooser.move(grid.columns)
            Keys.onLeftPressed: function(event) {
                if (text.length > 0 && cursorPosition > 0) {
                    event.accepted = false;
                    return;
                }
                chooser.move(-1);
            }
            Keys.onRightPressed: function(event) {
                if (text.length > 0 && cursorPosition < text.length) {
                    event.accepted = false;
                    return;
                }
                chooser.move(1);
            }
            Keys.onTabPressed: chooser.showCategory(chooser.category + 1)
            Keys.onBacktabPressed: chooser.showCategory(chooser.category - 1)
            Keys.onReturnPressed: chooser.choose(chooser.currentIndex)
            Keys.onEnterPressed: chooser.choose(chooser.currentIndex)
        }

        Flow {
            id: tabs
            anchors.top: search.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.topMargin: chooser.scaledSize(10)
            spacing: 6

            Repeater {
                model: chooser.categoryNames

                Rectangle {
                    required property string modelData
                    required property int index
                    readonly property bool active: search.text.length === 0 && index === chooser.category
                    width: tabLabel.implicitWidth + 18
                    height: chooser.scaledSize(26)
                    radius: height / 2
                    color: active ? Qt.alpha(chooser.highlightColor, 0.3)
                         : tabHover.hovered ? Qt.alpha(chooser.textColor, 0.08) : "transparent"
                    border.width: 1
                    border.color: active ? "transparent" : Qt.alpha(chooser.textColor, 0.12)

                    Text {
                        id: tabLabel
                        anchors.centerIn: parent
                        text: parent.modelData
                        color: parent.active ? chooser.textColor : chooser.mutedColor
                        font.family: chooser.fontFamily
                        font.pixelSize: chooser.scaledSize(12)
                    }

                    HoverHandler {
                        id: tabHover
                        cursorShape: Qt.PointingHandCursor
                    }

                    TapHandler {
                        onTapped: {
                            chooser.showCategory(parent.index);
                            search.forceActiveFocus();
                        }
                    }
                }
            }
        }

        GridView {
            id: grid
            objectName: "symbolGrid"
            readonly property int columns: Math.max(1, Math.round(width / cellWidth))
            anchors.top: tabs.bottom
            anchors.bottom: details.top
            anchors.horizontalCenter: parent.horizontalCenter
            // Whole cells only, so the grid sits in the middle.
            width: Math.max(cellWidth, Math.floor(parent.width / cellWidth) * cellWidth)
            anchors.topMargin: chooser.scaledSize(12)
            anchors.bottomMargin: chooser.scaledSize(8)
            clip: true
            model: chooser.symbols
            currentIndex: chooser.currentIndex
            cellWidth: chooser.scaledSize(52)
            cellHeight: chooser.scaledSize(48)
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Item {
                required property var modelData
                required property int index
                readonly property bool selected: index === chooser.currentIndex
                width: grid.cellWidth
                height: grid.cellHeight

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 3
                    radius: 7
                    color: parent.selected ? chooser.highlightColor : cellHover.hovered
                         ? Qt.alpha(chooser.textColor, 0.08) : Qt.alpha(chooser.textColor, 0.03)
                }

                Text {
                    anchors.centerIn: parent
                    width: parent.width - 8
                    horizontalAlignment: Text.AlignHCenter
                    text: parent.modelData.glyph
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: parent.selected ? chooser.highlightTextColor : chooser.textColor
                    font.pixelSize: chooser.scaledSize(parent.modelData.glyph.length > 2 ? 14 : 20)
                }

                HoverHandler {
                    id: cellHover
                    cursorShape: Qt.PointingHandCursor
                    onHoveredChanged: if (hovered) chooser.currentIndex = parent.index
                }

                TapHandler {
                    onTapped: chooser.choose(parent.index)
                }
            }
        }

        Label {
            anchors.centerIn: grid
            visible: chooser.symbols.length === 0
            text: qsTr("No symbols match")
            color: chooser.mutedColor
            font.family: chooser.fontFamily
            font.pixelSize: chooser.scaledSize(13)
        }

        Item {
            id: details
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: commandLabel.height + hint.height + 4

            Text {
                id: commandLabel
                objectName: "symbolCommand"
                anchors.top: parent.top
                anchors.left: parent.left
                text: chooser.current ? chooser.current.command : ""
                textFormat: Text.PlainText
                color: chooser.textColor
                font.family: chooser.fontFamily
                font.pixelSize: chooser.scaledSize(14)
            }

            Text {
                anchors.baseline: commandLabel.baseline
                anchors.left: commandLabel.right
                anchors.leftMargin: 12
                anchors.right: parent.right
                visible: chooser.current !== null && chooser.current.package.length > 0
                text: chooser.current ? qsTr("needs the %1 package").arg(chooser.current.package) : ""
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: chooser.mutedColor
                font.family: chooser.fontFamily
                font.pixelSize: chooser.scaledSize(11)
            }

            Label {
                id: hint
                anchors.top: commandLabel.bottom
                anchors.topMargin: 4
                anchors.left: parent.left
                anchors.right: parent.right
                text: qsTr("Arrows choose, Tab changes category, Enter writes it at the caret")
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: chooser.mutedColor
                opacity: 0.7
                font.family: chooser.fontFamily
                font.pixelSize: chooser.scaledSize(11)
            }
        }
    }
}
