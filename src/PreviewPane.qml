import QtQuick
import QtWebEngine

// The document rendered: Markdown as HTML, math typeset by MathJax. Only the
// app loads this, through a Loader, so nothing else pulls in the web engine.
Item {
    id: pane

    property int fontPixelSize: 20
    property color pageColor: "#101010"
    // Where to land on the first load, as a fraction of the way down, so the
    // preview opens on what the writer was looking at.
    property real initialFraction: 0
    readonly property bool loaded: view.loadProgress === 100 && !view.loading

    // A new page for the theme, font or width; a new body for an edit.
    function reload() {
        view.loadHtml(backend.previewHtml(fontPixelSize), backend.previewBaseUrl());
    }

    function refresh() {
        if (!loaded) {
            reload();
            return;
        }
        view.runJavaScript("setBody(" + JSON.stringify(backend.previewBody()) + ")");
    }

    function scrollFraction(callback) {
        view.runJavaScript("scrollFraction()", function(fraction) {
            callback(typeof fraction === "number" ? fraction : 0);
        });
    }

    function scrollBy(pixels) {
        view.runJavaScript("window.scrollBy(0, " + Math.round(pixels) + ")");
    }

    function giveFocus() {
        view.forceActiveFocus();
    }

    WebEngineView {
        id: view
        objectName: "previewView"
        anchors.fill: parent
        backgroundColor: pane.pageColor
        settings.localContentCanAccessFileUrls: true
        settings.javascriptCanOpenWindows: false
        settings.showScrollBars: true

        onLoadingChanged: function(info) {
            if (info.status === WebEngineLoadingInfo.LoadSucceededStatus && pane.initialFraction > 0)
                runJavaScript("scrollToFraction(" + pane.initialFraction + ")");
        }

        // A link opens in the app the desktop picks for it, never in the
        // preview itself; a jump within the page (a footnote) stays.
        onNavigationRequested: function(request) {
            if (request.navigationType !== WebEngineNavigationRequest.LinkClickedNavigation) {
                request.accept();
                return;
            }
            const target = String(request.url);
            if (target.split("#")[0] === String(view.url).split("#")[0]) {
                request.accept();
                return;
            }
            request.reject();
            Qt.openUrlExternally(request.url);
        }

        onNewWindowRequested: function(request) {
            Qt.openUrlExternally(request.requestedUrl);
        }

        // Chromium's menu offers Back and Reload, which mean nothing here.
        onContextMenuRequested: function(request) {
            request.accepted = true;
        }
    }

    Component.onCompleted: reload()
}
