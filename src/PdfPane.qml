import QtQuick
import QtQuick.Controls
import QtQuick.Pdf

// The compiled PDF beside the source. A new build loads into a second
// document out of sight and takes over only once it is ready, so the pages
// neither flash nor lose their place.
Item {
    id: pane
    objectName: "pdfPane"

    property url source
    // Counts up with each build that wrote the PDF again.
    property int revision: 0
    // Counts the loads, so that each has an address of its own.
    property int loads: 0
    property string buildState: "idle"
    property var errors: []
    // Errors, then warnings and bad boxes: {file, line, message, severity}.
    property var issues: []
    property int warningCount: 0
    property int checkCount: 0
    property color warningColor: "#e5c07b"
    // The box SyncTeX found for the caret, {page, x, y, width, height} in
    // points, shown for a moment.
    property var highlight: null
    property bool issuesOpen: false
    // auto or an engine, and what auto picks.
    property string engineChoice: "auto"
    property string detectedEngine: "pdflatex"
    property bool hasFile: false
    property real textScale: 1
    property real scrollFactor: 2
    property string fontFamily: "IBM Plex Mono"
    property color pageColor: "#101010"
    property color panelColor: "#1c1c1c"
    property color textColor: "#eeeeee"
    property color mutedColor: "#909191"
    property color accentColor: "#5584aa"
    property color errorColor: "#e06c75"
    property color borderColor: "#303030"
    // 0 fits the page width to the pane; anything else is points to pixels.
    property real zoom: 0

    readonly property bool hasSource: source.toString().length > 0
    readonly property var shown: first.active ? first : second
    readonly property bool ready: hasSource && shown.status === PdfDocument.Ready
    readonly property real margin: 16
    readonly property real fitScale: ready && shown.maxPageWidth > 0
        ? Math.max(0.1, (view.width - 2 * margin) / shown.maxPageWidth) : 1
    readonly property real scale: zoom > 0 ? zoom : fitScale

    signal errorActivated(var error)
    signal compileFromScratchRequested()
    signal engineRequested(string engine)

    function engineName(engine) {
        return engine === "xelatex" ? "XeLaTeX" : engine === "lualatex" ? "LuaLaTeX" : "pdfLaTeX";
    }

    // Ctrl+click or double click on a page, in points from its top left.
    signal inverseRequested(int page, real x, real y)

    function issueColor(severity) {
        return severity === "error" ? errorColor : severity === "warning" ? warningColor
             : severity === "check" ? accentColor : mutedColor;
    }

    // Where a page starts in the list, all pages before it laid end to end.
    function pageTop(page) {
        var top = 0;
        for (var i = 0; i < page && i < shown.pageCount; ++i)
            top += Math.round(shown.pagePointSize(i).height * scale) + view.spacing;
        return top;
    }

    // Brings a SyncTeX box into view, a third of the way down, and marks it.
    function showBox(box) {
        if (!ready || !box || box.page === undefined)
            return;
        var y = pageTop(box.page) + box.y * scale;
        view.contentY = view.originY + Math.max(0, y - view.height / 3);
        view.returnToBounds();
        var pageWidth = shown.pagePointSize(box.page).width * scale;
        var x = (view.contentWidth - pageWidth) / 2 + box.x * scale;
        if (x < view.contentX || x + box.width * scale > view.contentX + view.width)
            view.contentX = Math.max(0, Math.min(view.contentWidth - view.width, x - pane.margin));
        highlight = box;
        highlightFade.restart();
    }

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function giveFocus() {
        view.forceActiveFocus();
    }

    function reload() {
        // Reads source itself: onSourceChanged can run before hasSource,
        // a binding on source, has caught up with it.
        if (source.toString().length === 0) {
            first.source = "";
            second.source = "";
            return;
        }
        // Each load gets its own address: page images are kept by address,
        // so the same file under the same one would never be drawn again.
        // The query leaves the local file it names as it is.
        var next = first.active ? second : first;
        next.source = source.toString() + "?build=" + (++loads);
    }

    // Zooms about the middle of what is in view.
    function setZoom(value) {
        var anchor = view.contentHeight > 0
            ? (view.contentY - view.originY + view.height / 2) / view.contentHeight : 0;
        zoom = value;
        Qt.callLater(function() {
            view.contentY = view.originY + anchor * view.contentHeight - view.height / 2;
            view.returnToBounds();
        });
    }

    function zoomBy(factor) {
        setZoom(Math.max(0.25, Math.min(6, scale * factor)));
    }

    function swapIn(document) {
        if (document.status !== PdfDocument.Ready)
            return;
        var y = view.contentY;
        var other = document === first ? second : first;
        document.active = true;
        other.active = false;
        Qt.callLater(function() {
            view.contentY = y;
            view.returnToBounds();
        });
    }

    onSourceChanged: reload()
    onRevisionChanged: reload()
    Component.onCompleted: reload()

    PdfDocument {
        id: first
        property bool active: true
        onStatusChanged: if (!active) pane.swapIn(first)
    }

    PdfDocument {
        id: second
        property bool active: false
        onStatusChanged: if (!active) pane.swapIn(second)
    }

    Rectangle {
        anchors.fill: parent
        color: pane.pageColor
    }

    Rectangle {
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        width: 1
        color: pane.borderColor
    }

    // What the last build did, and the zoom.
    Item {
        id: header
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 1
        height: pane.scaledSize(34)

        Rectangle {
            id: stateDot
            anchors.left: parent.left
            anchors.leftMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            width: 8
            height: 8
            radius: 4
            color: pane.buildState === "failed" ? pane.errorColor
                 : pane.buildState === "running" ? pane.accentColor
                 : pane.warningCount > 0 ? pane.warningColor : pane.mutedColor
            opacity: pane.buildState === "idle" ? 0.4 : 1
            SequentialAnimation on opacity {
                running: pane.buildState === "running"
                loops: Animation.Infinite
                NumberAnimation { to: 0.3; duration: 450 }
                NumberAnimation { to: 1; duration: 450 }
            }
        }

        Label {
            id: stateLabel
            anchors.left: stateDot.right
            anchors.leftMargin: 8
            anchors.right: zoomControls.left
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font.family: pane.fontFamily
            font.pixelSize: pane.scaledSize(12)
            color: pane.errors.length > 0 && pane.buildState !== "running" ? pane.errorColor
                 : pane.warningCount > 0 && pane.buildState !== "running" ? pane.warningColor
                 : pane.mutedColor
            text: {
                if (pane.buildState === "running")
                    return qsTr("Compiling…");
                var parts = [];
                if (pane.errors.length > 0)
                    parts.push(qsTr("%n errors", "", pane.errors.length));
                if (pane.warningCount > 0)
                    parts.push(qsTr("%n warnings", "", pane.warningCount));
                if (pane.checkCount > 0)
                    parts.push(qsTr("%n suggestions", "", pane.checkCount));
                if (parts.length === 0)
                    return pane.buildState === "succeeded" ? qsTr("PDF up to date") : "";
                var first = pane.issues.length > 0 ? " — " + pane.issues[0].message : "";
                return (pane.issuesOpen ? "▾ " : "▸ ") + parts.join(", ") + (pane.issuesOpen ? "" : first);
            }

            MouseArea {
                anchors.fill: parent
                enabled: pane.issues.length > 0
                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: pane.issuesOpen = !pane.issuesOpen
            }
        }

        // Build settings: the engine, and a build from scratch.
        Label {
            id: buildMenuButton
            objectName: "buildMenuButton"
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            visible: pane.hasFile
            text: "⋯"
            width: pane.scaledSize(24)
            horizontalAlignment: Text.AlignHCenter
            color: buildMenuHover.hovered || buildMenu.opened ? pane.textColor : pane.mutedColor
            font.pixelSize: pane.scaledSize(16)
            HoverHandler {
                id: buildMenuHover
                cursorShape: Qt.PointingHandCursor
            }
            TapHandler {
                onTapped: buildMenu.popup(buildMenuButton, 0, buildMenuButton.height)
            }

            Menu {
                id: buildMenu
                objectName: "buildMenu"
                MenuItem {
                    text: qsTr("Recompile from Scratch")
                    onTriggered: pane.compileFromScratchRequested()
                }
                MenuSeparator {}
                MenuItem {
                    checkable: true
                    checked: pane.engineChoice === "auto"
                    text: qsTr("Automatic (%1)").arg(pane.engineName(pane.detectedEngine))
                    onTriggered: pane.engineRequested("auto")
                }
                Repeater {
                    model: ["pdflatex", "xelatex", "lualatex"]
                    delegate: MenuItem {
                        required property string modelData
                        checkable: true
                        checked: pane.engineChoice === modelData
                        text: pane.engineName(modelData)
                        onTriggered: pane.engineRequested(modelData)
                    }
                }
            }
        }

        Row {
            id: zoomControls
            anchors.right: buildMenuButton.visible ? buildMenuButton.left : parent.right
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            spacing: 2
            visible: pane.ready

            Repeater {
                model: [
                    { label: "−", action: "out" },
                    { label: pane.zoom > 0 ? Math.round(pane.scale * 100) + "%" : qsTr("Fit"), action: "fit" },
                    { label: "+", action: "in" }
                ]
                delegate: Label {
                    required property var modelData
                    text: modelData.label
                    color: zoomHover.hovered ? pane.textColor : pane.mutedColor
                    font.family: pane.fontFamily
                    font.pixelSize: pane.scaledSize(modelData.action === "fit" ? 11 : 15)
                    width: Math.max(implicitWidth, pane.scaledSize(22))
                    horizontalAlignment: Text.AlignHCenter
                    HoverHandler {
                        id: zoomHover
                        cursorShape: Qt.PointingHandCursor
                    }
                    TapHandler {
                        onTapped: {
                            if (modelData.action === "in")
                                pane.zoomBy(1.15);
                            else if (modelData.action === "out")
                                pane.zoomBy(1 / 1.15);
                            else
                                pane.setZoom(0);
                        }
                    }
                }
            }
        }
    }

    ListView {
        id: view
        objectName: "pdfPages"
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: 1
        clip: true
        visible: pane.ready
        model: pane.ready ? pane.shown.pageCount : 0
        spacing: 12
        topMargin: 4
        bottomMargin: pane.margin
        cacheBuffer: Math.max(0, height)
        boundsBehavior: Flickable.StopAtBounds
        flickableDirection: Flickable.AutoFlickIfNeeded
        contentWidth: Math.max(width, pane.shown.maxPageWidth * pane.scale + 2 * pane.margin)
        activeFocusOnTab: true
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }

        Keys.onPressed: function(event) {
            var step = event.key === Qt.Key_Down ? 60 : event.key === Qt.Key_Up ? -60
                     : event.key === Qt.Key_PageDown || event.key === Qt.Key_Space ? view.height * 0.9
                     : event.key === Qt.Key_PageUp ? -view.height * 0.9 : 0;
            if (step === 0)
                return;
            view.contentY += step;
            view.returnToBounds();
            event.accepted = true;
        }

        delegate: Item {
            id: page
            required property int index
            readonly property size points: pane.shown.pagePointSize(index)
            width: view.contentWidth
            height: Math.round(points.height * pane.scale)

            Rectangle {
                id: paper
                x: Math.round((page.width - width) / 2)
                width: Math.round(page.points.width * pane.scale)
                height: page.height
                color: "white"

                // Ctrl+click or a double click asks where this came from.
                TapHandler {
                    acceptedModifiers: Qt.ControlModifier
                    onTapped: function(point) {
                        pane.inverseRequested(page.index, point.position.x / pane.scale,
                                              point.position.y / pane.scale);
                    }
                }
                TapHandler {
                    acceptedModifiers: Qt.NoModifier
                    onDoubleTapped: function(point) {
                        pane.inverseRequested(page.index, point.position.x / pane.scale,
                                              point.position.y / pane.scale);
                    }
                }

                PdfPageImage {
                    anchors.fill: parent
                    document: pane.shown
                    currentFrame: page.index
                    // Drawn at once rather than in the background, so a new
                    // build never shows a blank page while it renders.
                    asynchronous: false
                    cache: false
                    sourceSize.width: Math.round(paper.width * Screen.devicePixelRatio)
                    sourceSize.height: Math.round(paper.height * Screen.devicePixelRatio)
                }

                Rectangle {
                    readonly property var box: pane.highlight
                    visible: box !== null && box.page === page.index
                    x: visible ? box.x * pane.scale - 3 : 0
                    y: visible ? box.y * pane.scale - 3 : 0
                    width: visible ? box.width * pane.scale + 6 : 0
                    height: visible ? box.height * pane.scale + 6 : 0
                    radius: 3
                    color: Qt.alpha(pane.accentColor, 0.18)
                    border.color: pane.accentColor
                    border.width: 2
                    opacity: highlightFade.running ? 1 - highlightFade.progress : 0
                }
            }
        }

        // The editor's touchpad speed, and Ctrl+scroll to zoom.
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onWheel: function(wheel) {
                if (wheel.modifiers & Qt.ControlModifier) {
                    var steps = wheel.pixelDelta.y !== 0 ? wheel.pixelDelta.y / 50 : wheel.angleDelta.y / 120;
                    pane.zoomBy(Math.pow(1.1, steps));
                    wheel.accepted = true;
                    return;
                }
                var dy = wheel.pixelDelta.y !== 0 ? wheel.pixelDelta.y * pane.scrollFactor
                                                  : wheel.angleDelta.y / 120 * 90;
                var dx = wheel.pixelDelta.x !== 0 ? wheel.pixelDelta.x * pane.scrollFactor
                                                  : wheel.angleDelta.x / 120 * 90;
                var top = view.originY - view.topMargin;
                var bottom = Math.max(top, view.originY + view.contentHeight + view.bottomMargin - view.height);
                view.contentY = Math.max(top, Math.min(bottom, view.contentY - dy));
                var right = Math.max(0, view.contentWidth - view.width);
                view.contentX = Math.max(0, Math.min(right, view.contentX - dx));
                wheel.accepted = true;
            }
        }
    }

    // The mark on a SyncTeX box fades over two seconds.
    Timer {
        id: highlightFade
        property real progress: 0
        property real started: 0
        interval: 30
        repeat: true
        onRunningChanged: if (running) { started = Date.now(); progress = 0; }
        onTriggered: {
            progress = Math.min(1, (Date.now() - started) / 2200);
            if (progress >= 1)
                stop();
        }
    }

    // Every problem of the last build, under the header.
    Rectangle {
        id: issuePanel
        objectName: "issuePanel"
        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 1
        height: Math.min(issueList.contentHeight + 12, pane.height * 0.45)
        visible: pane.issuesOpen && pane.issues.length > 0
        color: pane.panelColor
        border.color: pane.borderColor

        ListView {
            id: issueList
            anchors.fill: parent
            anchors.margins: 6
            clip: true
            model: pane.issues
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            delegate: Rectangle {
                id: row
                required property var modelData
                width: ListView.view.width
                height: Math.max(pane.scaledSize(24), message.implicitHeight + 8)
                radius: 4
                color: rowHover.hovered ? Qt.alpha(pane.textColor, 0.06) : "transparent"

                Rectangle {
                    id: dot
                    x: 8
                    anchors.verticalCenter: parent.verticalCenter
                    width: 7
                    height: 7
                    radius: 3.5
                    color: pane.issueColor(row.modelData.severity)
                }

                Label {
                    id: place
                    anchors.left: dot.right
                    anchors.leftMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    width: pane.scaledSize(120)
                    elide: Text.ElideMiddle
                    textFormat: Text.PlainText
                    color: pane.mutedColor
                    font.family: pane.fontFamily
                    font.pixelSize: pane.scaledSize(11)
                    text: row.modelData.file.split("/").pop()
                          + (row.modelData.line > 0 ? ":" + row.modelData.line : "")
                }

                Label {
                    id: message
                    anchors.left: place.right
                    anchors.leftMargin: 8
                    anchors.right: parent.right
                    anchors.rightMargin: 8
                    anchors.verticalCenter: parent.verticalCenter
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                    color: pane.textColor
                    font.family: pane.fontFamily
                    font.pixelSize: pane.scaledSize(12)
                    text: row.modelData.message
                }

                HoverHandler {
                    id: rowHover
                    cursorShape: Qt.PointingHandCursor
                }
                TapHandler {
                    onTapped: pane.errorActivated(row.modelData)
                }
            }
        }
    }

    Label {
        anchors.centerIn: parent
        width: parent.width - 48
        visible: !pane.ready
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        color: pane.mutedColor
        font.family: pane.fontFamily
        font.pixelSize: pane.scaledSize(13)
        text: !pane.hasFile ? qsTr("Save the document to build its PDF")
            : pane.buildState === "running" ? qsTr("Compiling…")
            : pane.buildState === "failed" ? qsTr("The document did not compile")
            : qsTr("No PDF yet")
    }
}
