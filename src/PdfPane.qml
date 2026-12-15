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
    property string buildState: "idle"
    property var errors: []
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

    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * textScale));
    }

    function giveFocus() {
        view.forceActiveFocus();
    }

    function reload() {
        if (!hasSource) {
            first.source = "";
            second.source = "";
            return;
        }
        var next = first.active ? second : first;
        next.source = "";
        next.source = source;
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
                 : pane.buildState === "running" ? pane.accentColor : pane.mutedColor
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
            color: pane.buildState === "failed" ? pane.errorColor : pane.mutedColor
            text: pane.buildState === "running" ? qsTr("Compiling…")
                : pane.buildState === "failed" && pane.errors.length > 0
                    ? qsTr("%n errors", "", pane.errors.length) + " — " + pane.errors[0].message
                : pane.buildState === "succeeded" ? qsTr("PDF up to date")
                : ""

            MouseArea {
                anchors.fill: parent
                enabled: pane.buildState === "failed" && pane.errors.length > 0
                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                onClicked: pane.errorActivated(pane.errors[0])
            }
        }

        Row {
            id: zoomControls
            anchors.right: parent.right
            anchors.rightMargin: 10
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
