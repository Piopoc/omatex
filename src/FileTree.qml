import QtQuick
import QtQuick.Controls

// The folder the document lives in, down the left side, each change marked
// the way git sees it. Only the app loads this, through a Loader.
Item {
    id: tree

    property var fileModel
    property string rootPath
    property var gitFiles: ({})
    property string currentFile
    // The file the build compiles, and those chosen as main in the tree.
    property string mainFile
    property var chosenMainFiles: ({})
    property real textScale: 1
    property string fontFamily: "IBM Plex Mono"
    property color panelColor: "#1c1c1c"
    property color textColor: "#eeeeee"
    property color mutedColor: "#909191"
    property color accentColor: "#5584aa"
    property color borderColor: "#303030"
    // Git's letters in the theme's colours.
    property color addedColor: "#7fbf7f"
    property color modifiedColor: "#e5c07b"
    property color deletedColor: "#e06c75"
    property color renamedColor: "#61afef"

    signal fileActivated(string path)
    signal leaveRequested()

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function giveFocus() {
        view.forceActiveFocus();
    }

    function codeColor(code) {
        switch (code) {
        case "A":
        case "U":
            return addedColor;
        case "M":
            return modifiedColor;
        case "D":
        case "!":
            return deletedColor;
        case "R":
            return renamedColor;
        }
        return textColor;
    }

    function isChosen(path) {
        var folder = path.slice(0, path.lastIndexOf("/"));
        return chosenMainFiles[folder] === path;
    }

    function activate(row, path) {
        if (backend.isDirectory(path))
            view.toggleExpanded(row);
        else
            fileActivated(path);
    }

    Rectangle {
        anchors.fill: parent
        color: tree.panelColor
    }

    Rectangle {
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.right: parent.right
        width: 1
        color: tree.borderColor
    }

    Label {
        id: header
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.topMargin: tree.scaledSize(12)
        anchors.leftMargin: 14
        anchors.rightMargin: 10
        text: tree.rootPath.length > 0 ? tree.rootPath.split("/").pop() : qsTr("Save the document to see its folder")
        textFormat: Text.PlainText
        wrapMode: tree.rootPath.length > 0 ? Text.NoWrap : Text.Wrap
        elide: tree.rootPath.length > 0 ? Text.ElideRight : Text.ElideNone
        color: tree.mutedColor
        font.family: tree.fontFamily
        font.pixelSize: tree.scaledSize(12)
        font.weight: Font.DemiBold
        font.capitalization: Font.AllUppercase
    }

    TreeView {
        id: view
        objectName: "fileTreeView"
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.topMargin: tree.scaledSize(8)
        anchors.rightMargin: 1
        clip: true
        visible: tree.rootPath.length > 0
        model: tree.rootPath.length > 0 ? tree.fileModel : null
        rootIndex: tree.rootPath.length > 0 ? backend.fileIndex(tree.rootPath) : undefined
        boundsBehavior: Flickable.StopAtBounds
        selectionModel: ItemSelectionModel {}
        // The file model has a column each for size, type and date; only the
        // name shows.
        columnWidthProvider: function(column) { return column === 0 ? view.width : 0; }
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        Keys.onReturnPressed: {
            if (view.currentRow >= 0)
                tree.activate(view.currentRow, backend.filePathAt(view.index(view.currentRow, 0)));
        }
        Keys.onEscapePressed: tree.leaveRequested()

        delegate: Item {
            id: entry
            required property TreeView treeView
            required property bool isTreeNode
            required property bool expanded
            required property bool hasChildren
            required property int depth
            required property int row
            required property bool current
            required property var model

            readonly property string path: model.filePath || ""
            readonly property bool folder: backend.isDirectory(path)
            readonly property string code: tree.gitFiles[path] || ""
            readonly property bool open: path === tree.currentFile
            readonly property bool main: path === tree.mainFile && path.length > 0
            readonly property bool tex: !folder && /\.tex$/i.test(path)

            implicitWidth: treeView.width
            implicitHeight: tree.scaledSize(26)

            Rectangle {
                anchors.fill: parent
                anchors.leftMargin: 6
                anchors.rightMargin: 6
                radius: 5
                color: entry.open ? Qt.alpha(tree.accentColor, 0.22)
                     : entry.current && view.activeFocus ? Qt.alpha(tree.textColor, 0.08)
                     : hover.hovered ? Qt.alpha(tree.textColor, 0.05) : "transparent"
            }

            Text {
                id: arrow
                x: 12 + entry.depth * tree.scaledSize(14)
                anchors.verticalCenter: parent.verticalCenter
                width: tree.scaledSize(12)
                text: entry.folder ? (entry.expanded ? "▾" : "▸") : ""
                color: tree.mutedColor
                font.pixelSize: tree.scaledSize(12)
            }

            Text {
                anchors.left: arrow.right
                anchors.leftMargin: 4
                anchors.right: mainMark.left
                anchors.rightMargin: 6
                anchors.verticalCenter: parent.verticalCenter
                text: entry.model.fileName || ""
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: entry.code.length > 0 ? tree.codeColor(entry.code)
                     : entry.folder ? tree.textColor : Qt.alpha(tree.textColor, 0.85)
                font.family: tree.fontFamily
                font.pixelSize: tree.scaledSize(13)
                font.weight: entry.open ? Font.DemiBold : Font.Normal
                font.strikeout: entry.code === "D"
            }

            // The file the build compiles; filled when chosen here.
            Text {
                id: mainMark
                anchors.right: status.left
                anchors.rightMargin: visible ? 6 : 0
                anchors.verticalCenter: parent.verticalCenter
                visible: entry.main || (entry.tex && tree.isChosen(entry.path))
                width: visible ? implicitWidth : 0
                text: tree.isChosen(entry.path) ? "◆ main" : "◇ main"
                color: tree.accentColor
                font.family: tree.fontFamily
                font.pixelSize: tree.scaledSize(10)
            }

            // A file's letter; a folder holding changes gets a dot in the
            // colour of the most pressing one.
            Text {
                id: status
                anchors.right: parent.right
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                text: entry.code.length === 0 ? "" : entry.folder ? "●" : entry.code
                color: tree.codeColor(entry.code)
                font.family: tree.fontFamily
                font.pixelSize: tree.scaledSize(entry.folder ? 8 : 12)
                font.weight: Font.DemiBold
            }

            HoverHandler {
                id: hover
                cursorShape: Qt.PointingHandCursor
            }

            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: function(point) {
                    if (!entry.tex)
                        return;
                    mainMenu.path = entry.path;
                    mainMenu.popup();
                }
            }

            TapHandler {
                onTapped: {
                    view.selectionModel.setCurrentIndex(view.index(entry.row, 0),
                                                        ItemSelectionModel.NoUpdate);
                    tree.activate(entry.row, entry.path);
                }
            }
        }
    }

    // Right click on a .tex file.
    Menu {
        id: mainMenu
        property string path
        MenuItem {
            text: tree.isChosen(mainMenu.path) ? qsTr("Stop Using as Main File") : qsTr("Use as Main File")
            onTriggered: backend.build.chooseMainFile(mainMenu.path)
        }
    }
}
