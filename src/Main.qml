import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Window
import "EditorMutations.js" as EditorMutations
import "SlashCommands.js" as SlashCommands

ApplicationWindow {
    id: win
    width: 1280
    height: 820
    minimumWidth: 720
    minimumHeight: 520
    visible: true
    title: (backend.modified ? "* " : "") + backend.fileName + " - omatex"

    readonly property bool darkMode: backend.darkMode
    readonly property color pageColor: backend.themeBackground
    readonly property color textColor: backend.themeForeground
    readonly property color mutedColor: darkMode ? "#909191" : "#aeb1b5"
    readonly property color selectionFill: backend.themeSelection
    readonly property color selectionTextColor: backend.themeSelectionForeground
    // The theme's shade for panels, which the search bar, font picker and
    // tooltips sit on.
    readonly property color panelColor: backend.themePanelBackground
    // The desktop's text size knob (GNOME's text-scaling-factor, which
    // `omarchy display text size` drives) anchored so its 12px default leaves
    // the app at the sizes it was designed around, times the user's own
    // text size set with Ctrl+= / Ctrl+- / Ctrl+wheel.
    readonly property real textScale: backend.textScale
    readonly property int editorFontPixelSize: scaledSize(20)
    readonly property int footerHeight: scaledSize(32)
    // Never wider than the Flickable's viewport, whatever the floor asks for:
    // a tiling compositor can resize the window below its minimum width.
    // The column holds backend.columnChars characters, or with 0 runs the
    // window's width less a margin of a few characters.
    readonly property int editorWidth: backend.columnChars > 0
        ? Math.min(Math.round(writerFontMetrics.averageCharacterWidth * backend.columnChars),
                   Math.max(360, editorAreaWidth - Math.round(writerFontMetrics.averageCharacterWidth * 20)),
                   Math.max(0, editorAreaWidth - 48))
        : Math.max(0, editorAreaWidth - 48 - Math.round(writerFontMetrics.averageCharacterWidth * 4))
    // The file tree down the left and the terminal along the bottom.
    property bool treeOpen: false
    // The sections down the left, under the tree when both are open.
    property bool outlineOpen: false
    readonly property bool sideOpen: treeOpen || outlineOpen
    property var outlineHeadings: []
    property int caretLine: 1
    property bool terminalOpen: false
    readonly property int treeWidth: Math.min(scaledSize(260), Math.round(width * 0.4))
    property int terminalHeight: Math.round(height * 0.35)
    readonly property int contentAreaWidth: width - (sideOpen ? treeWidth : 0)
    readonly property int contentBottomInset: footerHeight + (terminalOpen ? terminalHeight : 0)
    // While the terminal has the keyboard, the shell gets the Ctrl keys
    // (Ctrl+R searches history, Ctrl+K cuts a line), all but Ctrl+J.
    readonly property bool terminalFocused: terminalLoader.item ? terminalLoader.item.hasFocus : false
    readonly property bool appShortcuts: !terminalFocused
    property bool closeConfirmed: false
    property bool searchOpen: false
    property bool searchUpdating: false
    property bool searchReplacing: false
    property var searchMatches: []
    property int searchMatchIndex: -1
    property url pendingOpenUrl
    property string pendingAction: ""
    property bool replaceOpen: false
    property bool awaitingPendingSave: false
    property int lastWindowVisibility: Window.Windowed
    // The PDF beside the source, and the share of the width it takes.
    property bool pdfOpen: true
    property real pdfShare: 0.5
    readonly property int pdfWidth: pdfOpen ? Math.round(contentAreaWidth * pdfShare) : 0
    readonly property int editorAreaWidth: contentAreaWidth - pdfWidth
    // A line to put the caret on once the file being opened has loaded.
    property int pendingLine: -1
    // Where the "/" that opened the slash menu sits, or -1 with no menu.
    property int slashStart: -1
    // The argument being completed (\ref{…}, \cite{…}, \begin{…}): where
    // its word starts, and where Escape last dismissed a menu.
    property int completeStart: -1
    property string completeKind: ""
    property int completeDismissed: -1
    // Between the "/" key and the slash landing in the text, when the caret
    // may not have moved past it yet.
    property bool slashPending: false
    property var slashSnippets: []

    onVisibilityChanged: {
        if (visibility !== Window.Hidden && visibility !== Window.Minimized)
            lastWindowVisibility = visibility;
    }

    Material.theme: darkMode ? Material.Dark : Material.Light
    Material.accent: backend.themeAccent
    color: pageColor

    onClosing: function(close) {
        if (closeConfirmed || !backend.modified)
            return;

        close.accepted = false;
        pendingAction = "close";
        if (!unsavedChangesDialog.opened)
            unsavedChangesDialog.open();
    }

    function requestOpen(url) {
        if (!backend.modified) {
            backend.open(url);
            return;
        }
        pendingOpenUrl = url;
        pendingAction = "open";
        unsavedChangesDialog.open();
    }

    function completePendingAction() {
        var action = pendingAction;
        pendingAction = "";
        if (action === "close") {
            closeConfirmed = true;
            close();
        } else if (action === "open") {
            backend.open(pendingOpenUrl);
        }
    }

    FontMetrics {
        id: writerFontMetrics
        font.family: backend.editorFont
        font.pixelSize: win.editorFontPixelSize
    }

    // Every hardcoded size in the interface is expressed at text scale 1.
    function scaledSize(pixels) {
        return Math.max(1, Math.round(pixels * win.textScale));
    }

    function toggleFullScreen() {
        win.visibility = win.visibility === Window.FullScreen
            ? Window.Windowed
            : Window.FullScreen;
    }

    function togglePdf() {
        pdfOpen = !pdfOpen;
        if (!pdfOpen)
            editor.forceActiveFocus();
    }

    // Puts the caret at the start of a line, counted from 1.
    function goToLine(line) {
        var text = editor.text;
        var position = 0;
        for (var i = 1; i < line && position >= 0; ++i) {
            position = text.indexOf("\n", position);
            if (position >= 0)
                ++position;
        }
        if (position < 0)
            position = text.length;
        editor.forceActiveFocus();
        editor.cursorPosition = position;
        editorFlick.ensureCursorVisible();
    }

    function currentFilePath() {
        var url = backend.fileUrl.toString();
        return url.indexOf("file://") === 0 ? decodeURIComponent(url.slice(7)) : "";
    }

    // An error in this file moves the caret to it; one in another file of
    // the project opens that file first.
    function showError(error) {
        if (!error || !error.file)
            return;
        if (error.file === currentFilePath()) {
            if (error.line > 0) {
                goToLine(error.line);
                // chktex says where on the line, counted from 1.
                if (error.column > 1)
                    editor.cursorPosition = Math.min(editor.length, editor.cursorPosition + error.column - 1);
            }
            return;
        }
        pendingLine = error.line;
        requestOpen("file://" + error.file);
    }

    // SyncTeX: marks in the PDF what the line under the caret made.
    function showCaretInPdf() {
        var path = currentFilePath();
        if (!path)
            return;
        if (!pdfOpen)
            pdfOpen = true;
        var before = editor.text.slice(0, editor.cursorPosition);
        var line = before.split("\n").length;
        var column = editor.cursorPosition - before.lastIndexOf("\n") - 1;
        var box = backend.build.forwardSearch(path, line, column);
        if (!box || box.page === undefined) {
            backend.setStatus(qsTr("Nothing in the PDF for this line yet"));
            return;
        }
        if (pdfLoader.item)
            pdfLoader.item.showBox(box);
    }

    // And back: a click on the PDF opens the line that made it.
    function showPdfPlace(page, x, y) {
        var place = backend.build.inverseSearch(page, x, y);
        if (!place || !place.file) {
            backend.setStatus(qsTr("Nothing in the source for this place"));
            return;
        }
        showError(place);
    }

    function focusContent() {
        editor.forceActiveFocus();
    }

    function toggleTree() {
        if (treeOpen && treeLoader.item && treeLoader.item.activeFocus === false
                && !treeHasFocus()) {
            // Open but not in use: hand it the keyboard rather than close it.
            treeLoader.item.giveFocus();
            return;
        }
        treeOpen = !treeOpen;
        if (treeOpen) {
            treeLoader.active = true;
            backend.refreshGit();
            treeLoader.item.giveFocus();
        } else {
            focusContent();
        }
    }

    function refreshOutline() {
        outlineTimer.stop();
        if (outlineOpen)
            outlineHeadings = backend.outline();
    }

    function toggleOutline() {
        outlineOpen = !outlineOpen;
        if (outlineOpen) {
            caretLine = backend.lineAt(editor.cursorPosition);
            refreshOutline();
        } else {
            focusContent();
        }
    }

    // Sections follow the typing a moment later.
    Timer {
        id: outlineTimer
        interval: 400
        onTriggered: win.refreshOutline()
    }

    Connections {
        target: backend.build
        function onMainFileChanged() { win.refreshOutline(); }
    }

    function treeHasFocus() {
        var item = win.activeFocusItem;
        while (item) {
            if (item === treeLoader.item)
                return true;
            item = item.parent;
        }
        return false;
    }

    // The terminal opens in the saved file's folder; a document never saved
    // has none yet.
    function showTerminal() {
        if (terminalOpen && terminalLoader.item)
            return true;
        if (!terminalLoader.item && backend.terminalDirectory.length === 0) {
            backend.setStatus(qsTr("Save the document to open a terminal in its folder"));
            return false;
        }
        if (searchOpen)
            closeSearch();
        terminalLoader.active = true;
        terminalOpen = true;
        return terminalLoader.item !== null;
    }

    function toggleTerminal() {
        if (terminalOpen) {
            terminalOpen = false;
            focusContent();
            return;
        }
        if (showTerminal())
            terminalLoader.item.giveFocus();
    }

    function openTips() {
        var tips = backend.latexTips(editor.cursorPosition);
        tipsPanel.heading = tips.title;
        tipsPanel.commands = tips.tips;
        tipsPanel.open();
    }

    // Writes a tip at the caret; a selection goes where its caret would.
    function insertTip(body) {
        var start = editor.selectionStart;
        var end = editor.selectionEnd;
        var selected = editor.getText(start, end);
        if (selected.length > 0 && body.indexOf("{{cursor}}") >= 0)
            body = body.replace("{{cursor}}", selected + "{{cursor}}");
        var expanded = SlashCommands.expand(body);
        editor.forceActiveFocus();
        EditorMutations.replaceRange(editor, start, end, expanded.text, expanded.caret, expanded.caret);
    }

    // A symbol goes in as its command, inside $…$ in the text. In a formula
    // a space keeps "\alpha" from running into a letter after it.
    function insertSymbol(symbol) {
        var start = editor.selectionStart;
        var body = symbol.body;
        if (!backend.insideMath(start)) {
            body = "$" + body + "$";
        } else if (body.indexOf("{{cursor}}") < 0 && /[A-Za-z]$/.test(body)
                   && /^[A-Za-z]/.test(editor.getText(editor.selectionEnd, editor.selectionEnd + 1))) {
            body += " ";
        }
        insertTip(body);
    }

    // Writes what backend.pasteImage or importImages made; false when
    // there was no image, so the caller goes on.
    function insertImages(result) {
        if (result.error) {
            backend.setStatus(result.error);
            return true;
        }
        if (!result.body)
            return false;
        insertTip(result.body);
        backend.setStatus(result.status);
        return true;
    }

    // Folding: what can fold, refreshed a moment after typing and at once
    // when lines hide or show; foldLayout bumps when lines move.
    property var foldList: []
    property int foldLayout: 0
    property int lastCaret: 0

    function refreshFolds() {
        foldTimer.stop();
        foldList = backend.foldRanges();
        ++foldLayout;
    }

    function foldAtCaret() {
        if (backend.unfoldAt(editor.cursorPosition))
            return;
        var caret = backend.foldAt(editor.cursorPosition);
        if (caret >= 0)
            editor.cursorPosition = caret;
    }

    Timer {
        id: foldTimer
        interval: 300
        onTriggered: win.refreshFolds()
    }

    Connections {
        target: backend
        function onFoldsChanged() { win.refreshFolds(); }
    }

    function openGitPanel() {
        backend.refreshGit();
        gitPanel.commands = backend.gitCommands();
        gitPanel.open();
    }

    // A fresh shell needs a moment to show its prompt, or the command would
    // be echoed before it.
    function runInTerminal(command, caretBack) {
        var fresh = !terminalLoader.item;
        if (!showTerminal())
            return;
        if (fresh) {
            terminalTyping.command = command;
            terminalTyping.caretBack = caretBack;
            terminalTyping.restart();
        } else {
            terminalLoader.item.type(command, caretBack);
        }
    }

    Timer {
        id: terminalTyping
        property string command
        property int caretBack: 0
        interval: 400
        onTriggered: {
            if (terminalLoader.item)
                terminalLoader.item.type(command, caretBack);
        }
    }

    // The tree's marks and the git panel follow what happens in the
    // terminal and elsewhere while either is in view.
    Timer {
        interval: 3000
        repeat: true
        running: win.treeOpen || gitPanel.opened
        onTriggered: backend.refreshGit()
    }

    function openSlash(position) {
        slashSnippets = backend.snippets();
        slashStart = position;
        slashPending = true;
        slashMenu.currentIndex = 0;
        Qt.callLater(function() {
            slashPending = false;
            updateSlash();
        });
    }

    function closeSlash() {
        slashStart = -1;
        slashPending = false;
        slashMenu.close();
    }

    // Follows the caret: the menu lives while the caret sits past its "/"
    // on the same word, and shows only while something matches.
    function updateSlash() {
        if (slashStart < 0 || slashPending)
            return;
        var caret = editor.cursorPosition;
        if (caret <= slashStart || editor.selectionStart !== editor.selectionEnd
                || editor.getText(slashStart, slashStart + 1) !== "/") {
            closeSlash();
            return;
        }
        var query = editor.getText(slashStart + 1, caret);
        if (/\s/.test(query)) {
            closeSlash();
            return;
        }
        slashMenu.items = SlashCommands.matchSnippets(slashSnippets, query);
        if (slashMenu.items.length === 0) {
            slashMenu.close();
            return;
        }
        var rect = editor.positionToRectangle(slashStart);
        slashMenu.x = rect.x;
        slashMenu.y = rect.y + rect.height + 4;
        if (!slashMenu.opened)
            slashMenu.open();
    }

    // Opens on typing inside an argument it can complete, then follows the
    // caret until it leaves it; moving the caret alone never opens it.
    function updateCompletion(typed) {
        if (slashStart >= 0 || editor.selectionStart !== editor.selectionEnd) {
            closeCompletion();
            return;
        }
        var context = backend.completionContext(editor.cursorPosition);
        if (!context.kind) {
            closeCompletion();
            completeDismissed = -1;
            return;
        }
        if (context.start === completeDismissed)
            return;
        if (!completeMenu.opened && !typed)
            return;
        if (!completeMenu.opened)
            backend.refreshCompletions();
        if (!completeMenu.opened || context.start !== completeStart)
            completeMenu.currentIndex = 0;
        completeStart = context.start;
        completeKind = context.kind;
        var items = backend.completions(context.kind, context.query);
        if (items.length === 0) {
            completeMenu.close();
            return;
        }
        completeMenu.items = items;
        var rect = editor.positionToRectangle(context.start);
        completeMenu.x = rect.x;
        completeMenu.y = rect.y + rect.height + 4;
        if (!completeMenu.opened)
            completeMenu.open();
    }

    function closeCompletion() {
        completeStart = -1;
        completeKind = "";
        if (completeMenu.opened)
            completeMenu.close();
    }

    // Writes the key over what is typed of it, and closes the brace.
    function acceptCompletion(item) {
        var start = completeStart;
        var end = editor.cursorPosition;
        if (start < 0 || !item)
            return;
        // The rest of a key the caret sits inside goes too.
        var after = editor.getText(end, Math.min(editor.length, end + 200));
        end += /^[^,}\s{\\]*/.exec(after)[0].length;
        var closed = editor.getText(end, end + 1) === "}";
        var text = item.label + (closed ? "" : "}");
        completeDismissed = start;
        closeCompletion();
        editor.forceActiveFocus();
        EditorMutations.replaceRange(editor, start, end, text);
        editor.cursorPosition = start + text.length + (closed ? 1 : 0);
    }

    function acceptSlash(snippet) {
        var start = slashStart;
        var end = editor.cursorPosition;
        closeSlash();
        if (start < 0 || !snippet)
            return;
        var expanded = SlashCommands.expand(snippet.body);
        editor.forceActiveFocus();
        EditorMutations.replaceRange(editor, start, end, expanded.text,
                                     expanded.caret, expanded.caret);
    }

    // Only the search field and the next and previous controls select a
    // match. When the document changes underneath, the matches follow along
    // without taking the writer's caret.
    function updateSearch(selectMatch) {
        searchDelay.stop();
        var previous = searchMatchIndex >= 0 ? searchMatches[searchMatchIndex] : 0;
        searchMatches = backend.searchMatches(searchField.text);
        searchMatchIndex = selectMatch ? (searchMatches.length > 0 ? 0 : -1)
                                       : matchAtOrAfter(previous);
        showSearchMatch(selectMatch);
    }

    function matchAtOrAfter(position) {
        for (var i = 0; i < searchMatches.length; ++i) {
            if (searchMatches[i] >= position)
                return i;
        }
        return searchMatches.length > 0 ? 0 : -1;
    }

    function showSearchMatch(selectMatch) {
        var start = searchMatchIndex >= 0 ? searchMatches[searchMatchIndex] : -1;
        searchUpdating = true;
        backend.setSearchHighlight(searchField.text, start);
        if (selectMatch && start >= 0) {
            editor.select(start, start + searchField.text.length);
            editorFlick.ensureCursorVisible();
        }
        searchUpdating = false;
    }

    // Typing in the search field waits for a pause before searching, so
    // anything that acts on the matches catches up with the field first.
    function flushSearch() {
        if (searchDelay.running)
            updateSearch(true);
    }

    function moveSearch(direction) {
        // A pending search lands on its first match, which is where the
        // writer meant to go, rather than one past it.
        if (searchDelay.running) {
            updateSearch(true);
            return;
        }
        if (searchMatches.length === 0)
            return;
        searchMatchIndex = (searchMatchIndex + direction + searchMatches.length)
                           % searchMatches.length;
        showSearchMatch(true);
    }

    // The matches stop following the field and the text while the bar is
    // closed, and a search still waiting for a pause is dropped on closing,
    // so opening the bar searches again for what the field holds.
    function openSearch(withReplace) {
        searchOpen = true;
        if (withReplace)
            replaceOpen = true;
        searchField.forceActiveFocus();
        searchField.selectAll();
        // A search still waiting in an open bar lands on its first match.
        updateSearch(searchDelay.running);
    }

    function closeSearch() {
        searchDelay.stop();
        // Hand focus to the editor before hiding the bar. Hiding the field
        // that holds focus leaves the input method with nothing focused for
        // a moment, and fcitx5 can then miss the next Ctrl+F.
        Qt.inputMethod.reset();
        editor.forceActiveFocus();
        searchOpen = false;
        searchUpdating = true;
        backend.setSearchHighlight("", -1);
        editor.deselect();
        searchUpdating = false;
        replaceOpen = false;
    }

    // Restyling a large document for each letter typed makes typing a word
    // stall, so the search waits until the typing pauses.
    Timer {
        id: searchDelay
        interval: 150
        onTriggered: win.updateSearch(true)
    }

    Shortcut {
        sequence: "Ctrl+S"
        enabled: win.appShortcuts
        onActivated: backend.save()
    }

    Shortcut {
        sequence: "Ctrl+R"
        enabled: win.appShortcuts
        onActivated: {
            win.openSearch(true);
        }
    }

    Shortcut {
        sequence: "Ctrl+H"
        enabled: win.appShortcuts
        onActivated: win.openGitPanel()
    }

    // The one shortcut the terminal does not keep for itself, so it can
    // always be put away.
    Shortcut {
        sequence: "Ctrl+J"
        onActivated: win.toggleTerminal()
    }

    Shortcut {
        sequence: "Ctrl+\\"
        enabled: win.appShortcuts
        onActivated: win.toggleTree()
    }

    Shortcut {
        sequence: "Ctrl+E"
        enabled: win.appShortcuts
        onActivated: win.togglePdf()
    }

    // Builds now rather than after the pause that follows typing.
    Shortcut {
        sequences: ["Ctrl+Return", "Ctrl+Enter"]
        enabled: win.appShortcuts
        onActivated: {
            if (backend.modified)
                backend.save();
            backend.build.compile();
        }
    }

    Shortcut {
        sequence: "Ctrl+Shift+O"
        enabled: win.appShortcuts
        onActivated: win.toggleOutline()
    }

    Shortcut {
        sequence: "Ctrl+Shift+F"
        enabled: win.appShortcuts
        onActivated: win.foldAtCaret()
    }

    Shortcut {
        sequence: "Ctrl+Shift+A"
        enabled: win.appShortcuts
        onActivated: backend.unfoldAll()
    }

    Shortcut {
        sequence: "Ctrl+M"
        enabled: win.appShortcuts
        onActivated: symbolPalette.open()
    }

    Shortcut {
        sequence: "Ctrl+T"
        enabled: win.appShortcuts
        onActivated: win.openTips()
    }

    Shortcut {
        sequence: "Ctrl+."
        enabled: win.appShortcuts
        onActivated: win.showCaretInPdf()
    }

    Shortcut {
        sequence: "Ctrl+Shift+W"
        enabled: win.appShortcuts
        onActivated: backend.cycleColumnWidth()
    }

    Shortcut {
        sequence: "Ctrl+B"
        context: Qt.WindowShortcut
        enabled: win.appShortcuts
        onActivated: editor.wrapCommand("textbf")
    }

    Shortcut {
        sequence: "Ctrl+I"
        context: Qt.WindowShortcut
        enabled: win.appShortcuts
        onActivated: editor.wrapCommand("emph")
    }

    Shortcut {
        sequence: "Ctrl+K"
        context: Qt.WindowShortcut
        enabled: win.appShortcuts
        onActivated: editor.insertLink()
    }

    Shortcut {
        sequences: ["Ctrl+?", "Ctrl+/", "F1"]
        enabled: win.appShortcuts
        onActivated: shortcutsDialog.open()
    }

    Shortcut {
        // Ctrl++ is a different shortcut to Qt, not a shifted Ctrl+=, and it is
        // the only one a layout that puts + on its own key can reach.
        sequences: ["Ctrl+=", "Ctrl++"]
        enabled: win.appShortcuts
        onActivated: backend.increaseTextSize()
    }

    Shortcut {
        sequence: "Ctrl+-"
        enabled: win.appShortcuts
        onActivated: backend.decreaseTextSize()
    }

    Shortcut {
        sequence: "Ctrl+0"
        enabled: win.appShortcuts
        onActivated: backend.resetTextSize()
    }

    Shortcut {
        sequence: "Ctrl+O"
        enabled: win.appShortcuts
        onActivated: backend.openDialog()
    }

    Shortcut {
        sequence: "Ctrl+N"
        enabled: win.appShortcuts
        onActivated: backend.newWindow()
    }

    Shortcut {
        sequence: "Ctrl+Shift+S"
        enabled: win.appShortcuts
        onActivated: backend.saveAsDialog()
    }

    Shortcut {
        sequences: ["Meta+F", "F11"]
        enabled: win.appShortcuts
        onActivated: toggleFullScreen()
    }

    Shortcut {
        sequence: "Ctrl+Z"
        context: Qt.WindowShortcut
        enabled: win.appShortcuts
        onActivated: editor.undo()
    }

    Shortcut {
        sequences: ["Ctrl+Shift+Z", "Ctrl+Y"]
        context: Qt.WindowShortcut
        enabled: win.appShortcuts
        onActivated: editor.redo()
    }

    Shortcut {
        sequence: "Ctrl+F"
        enabled: win.appShortcuts
        onActivated: {
            win.openSearch(false);
        }
    }

    Shortcut {
        sequence: "Ctrl+G"
        enabled: win.searchOpen && win.appShortcuts
        onActivated: win.moveSearch(1)
    }

    Connections {
        target: backend

        function onOpenDialogRequested() {
            if (typeof filePicker !== "undefined" && filePicker)
                filePicker.openFile(backend.suggestedOpenDirectory());
        }

        function onSaveDialogRequested(suggestedUrl) {
            if (typeof filePicker !== "undefined" && filePicker)
                filePicker.saveFile(suggestedUrl);
        }

        function onGitChanged() {
            if (gitPanel.opened)
                gitPanel.commands = backend.gitCommands();
        }

        function onSaveSucceeded() {
            backend.refreshGit();
            // Only a save the writer chose in the prompt carries out the
            // pending close or open, never an auto-save that lands meanwhile.
            const confirmed = win.awaitingPendingSave;
            win.awaitingPendingSave = false;
            if (confirmed && win.pendingAction !== "")
                win.completePendingAction();
        }


        // Inserting the file leaves the caret at its end; start at the top.
        function onFileOpened() {
            win.closeSlash();
            win.lastCaret = 0;
            win.refreshFolds();
            win.refreshOutline();
            editor.cursorPosition = 0;
            editorFlick.scrollTo(0);
            if (win.pendingLine > 0) {
                var line = win.pendingLine;
                win.pendingLine = -1;
                Qt.callLater(function() { win.goToLine(line); });
            }
            if (win.searchOpen) {
                win.searchMatchIndex = -1;
                win.updateSearch(false);
            }
        }

        function onSaveFailed() {
            // A failed save leaves the document as it was, so the close or
            // open it was for is off; a later save must not carry it out.
            win.awaitingPendingSave = false;
            win.pendingAction = "";
        }

        function onExternalChangeDetected(deleted, locallyModified) {
            externalChangeDialog.deleted = deleted;
            externalChangeDialog.locallyModified = locallyModified;
            externalChangeDialog.open();
        }
    }

    Connections {
        target: typeof filePicker !== "undefined" ? filePicker : null

        function onOpenSelected(url) {
            win.requestOpen(url);
        }

        function onSaveSelected(url) {
            backend.saveAs(url);
        }

        function onCancelled(forSave) {
            if (forSave) {
                win.awaitingPendingSave = false;
                win.pendingAction = "";
            }
        }

        function onFailed(message, forSave) {
            if (forSave) {
                win.awaitingPendingSave = false;
                win.pendingAction = "";
            }
            backend.setStatus(message);
        }
    }

    UnsavedChangesDialog {
        id: unsavedChangesDialog
        objectName: "unsavedChangesDialog"
        fileName: backend.fileName
        darkMode: win.darkMode
        pageColor: win.pageColor
        textScale: win.textScale
        textColor: win.textColor
        strongTextColor: win.textColor
        activeButtonColor: backend.themeAccent
        activeButtonLabelColor: backend.themeAccentForeground
        containerWidth: win.width
        containerHeight: win.height

        // Discard must still mean discard, so nothing is auto-saved while
        // the writer decides.
        onAboutToShow: backend.holdAutoSave(true)
        onClosed: backend.holdAutoSave(false)

        onDiscardRequested: {
            backend.discardRecovery();
            win.completePendingAction();
        }

        onSaveRequested: {
            win.awaitingPendingSave = true;
            backend.save();
        }
        onCancelRequested: win.pendingAction = ""
    }

    ExternalChangeDialog {
        id: externalChangeDialog
        darkMode: win.darkMode
        pageColor: win.pageColor
        textScale: win.textScale
        textColor: win.textColor
        strongTextColor: win.textColor
        activeButtonColor: backend.themeAccent
        activeButtonLabelColor: backend.themeAccentForeground
        containerWidth: win.width
        containerHeight: win.height

        onKeepRequested: backend.keepExternalVersion()
        onReloadRequested: backend.reloadFromDisk()
    }

    ShortcutsDialog {
        id: shortcutsDialog
        darkMode: win.darkMode
        pageColor: win.pageColor
        textScale: win.textScale
        textColor: win.textColor
        activeButtonColor: backend.themeAccent
        activeButtonLabelColor: backend.themeAccentForeground
        containerWidth: win.width
        containerHeight: win.height
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        // Images dropped on the text go in as figures where they land.
        DropArea {
            id: imageDrop
            objectName: "imageDrop"
            anchors.fill: editorFlick
            keys: ["text/uri-list"]
            onEntered: function(drag) { drag.accepted = drag.hasUrls; }
            onDropped: function(drop) {
                if (!drop.hasUrls)
                    return;
                var point = mapToItem(editor, drop.x, drop.y);
                editor.forceActiveFocus();
                editor.cursorPosition = editor.positionAt(point.x, point.y);
                if (win.insertImages(backend.importImages(drop.urls, editor.cursorPosition)))
                    drop.acceptProposedAction();
            }
        }

        Flickable {
            id: editorFlick
            objectName: "editorScroll"
            anchors.fill: parent
            anchors.leftMargin: 24 + (win.sideOpen ? win.treeWidth : 0)
            anchors.rightMargin: 24 + win.pdfWidth
            // Inset the scrolling area by the footer strip at both ends, so
            // scrolled text never runs under the footer buttons, status, or
            // word count, and stops just as far short of the top edge.
            anchors.topMargin: win.footerHeight
            anchors.bottomMargin: win.contentBottomInset
            clip: true
            contentWidth: width
            contentHeight: Math.max(height, editor.y + editor.implicitHeight + 220)
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {
                policy: ScrollBar.AsNeeded
                // Wheel scrolling moves contentY directly rather than
                // flicking the Flickable, so the bar has to be told about
                // that activity; linger briefly after the last event.
                active: hovered || pressed || wheelScroll.running || scrollLinger.running
            }

            // Also lingers after paging through the document from the
            // keyboard, so the bar shows where the jump landed. Writing past
            // the bottom edge scrolls too, but leaves the bar hidden.
            Timer {
                id: scrollLinger
                objectName: "scrollLinger"
                interval: 600
            }

            // Flickable turns a wheel notch into a flick sized by the small
            // application font, which crawls next to a browser. Reproduce
            // Chromium's wheel physics instead (cc::ScrollOffsetAnimationCurve):
            // each notch moves 3 lines of 40px towards a running target, the
            // animation gets shorter as the outstanding distance grows, and a
            // notch landing mid-animation carries the current velocity into
            // the new curve, so sustained spinning keeps picking up speed.
            readonly property real wheelStep: win.scaledSize(120)

            FrameAnimation {
                id: wheelScroll
                running: false

                property real startY: 0
                property real targetY: 0
                property real duration: 0.2
                // Cubic bezier easing; ease-in-out (0.42, 0, 0.58, 1) for a
                // fresh scroll, with y1 tilted on retarget so the curve's
                // initial slope matches the velocity it inherits.
                property real cx1: 0.42
                property real cy1: 0
                readonly property real cx2: 0.58
                readonly property real cy2: 1

                onTriggered: {
                    var x = elapsedTime / duration;
                    if (x >= 1) {
                        editorFlick.contentY = editorFlick.snapToPixel(targetY);
                        stop();
                        return;
                    }
                    editorFlick.contentY = editorFlick.snapToPixel(
                        startY + (targetY - startY) * curveY(solveCurve(x)));
                }

                function begin(from, to, dur, slope) {
                    startY = from;
                    targetY = to;
                    duration = dur;
                    cx1 = 0.42;
                    cy1 = 0.42 * Math.max(-1000, Math.min(1000, slope));
                    restart();
                }

                function retarget(newTarget) {
                    var s = solveCurve(Math.min(1, elapsedTime / duration));
                    var pos = startY + (targetY - startY) * curveY(s);
                    var delta = newTarget - pos;
                    if (Math.abs(delta) < 0.5) {
                        editorFlick.contentY = newTarget;
                        stop();
                        return;
                    }

                    var velocity = curveDY(s) / Math.max(1e-6, curveDX(s))
                        * (targetY - startY) / duration;
                    var dur = editorFlick.wheelDuration(delta);
                    // When already moving faster than the eased curve would,
                    // bound the duration by the time to target at the current
                    // velocity; the 2.5x covers the ease-out tail.
                    if (velocity !== 0 && delta / velocity > 0)
                        dur = Math.min(dur, delta / velocity * 2.5);
                    begin(pos, newTarget, dur, velocity * dur / delta);
                }

                // Cubic bezier through (0,0), (cx1,cy1), (cx2,cy2), (1,1),
                // evaluated by Newton-solving the curve parameter from x.
                function curveX(s) { return 3 * s * (1 - s) * ((1 - s) * cx1 + s * cx2) + s * s * s; }
                function curveY(s) { return 3 * s * (1 - s) * ((1 - s) * cy1 + s * cy2) + s * s * s; }
                function curveDX(s) { return 3 * (1 - s) * (1 - s) * cx1 + 6 * (1 - s) * s * (cx2 - cx1) + 3 * s * s * (1 - cx2); }
                function curveDY(s) { return 3 * (1 - s) * (1 - s) * cy1 + 6 * (1 - s) * s * (cy2 - cy1) + 3 * s * s * (1 - cy2); }

                function solveCurve(x) {
                    var s = x;
                    for (var i = 0; i < 8; ++i) {
                        var error = curveX(s) - x;
                        if (Math.abs(error) < 0.001)
                            break;
                        var d = curveDX(s);
                        if (Math.abs(d) < 1e-6)
                            break;
                        s = Math.max(0, Math.min(1, s - error / d));
                    }
                    return s;
                }
            }

            WheelHandler {
                // Wayland compositors route every pointer's scroll through
                // one seat device that Qt classifies as a touchpad, so the
                // device type cannot tell a mouse wheel from two-finger
                // scrolling. Distinguish by event shape instead: discrete
                // wheel notches arrive with only angleDelta set, while
                // finger scrolling carries pixel-precise pixelDelta.
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: function(wheel) {
                    if (wheel.modifiers & Qt.ControlModifier) {
                        editorFlick.zoomByWheel(wheel);
                        wheel.accepted = true;
                        return;
                    }

                    scrollLinger.restart();
                    // Pixel for pixel, the text crawls under the fingers.
                    if (wheel.pixelDelta.y !== 0)
                        editorFlick.scrollTo(editorFlick.clampContentY(
                            editorFlick.contentY - wheel.pixelDelta.y * backend.touchpadScrollFactor));
                    else
                        editorFlick.scrollByWheel(wheel);
                    wheel.accepted = true;
                }
            }

            onMovementStarted: wheelScroll.stop()
            onContentYChanged: editor.hoveredLinkUrl = ""

            // Ctrl+wheel changes the text size, as it does in a browser. A
            // wheel notch is a whole step, but a touchpad trickles in pixels,
            // so bank the fractions and step once a whole one is scrolled.
            property real zoomNotches: 0

            function zoomByWheel(wheel) {
                // Finger scrolling synthesizes an angleDelta too, so pixelDelta
                // is the one to test first, as in onWheel.
                var notches = wheel.pixelDelta.y !== 0
                    ? wheel.pixelDelta.y / 50
                    : wheel.angleDelta.y / 120;
                if (zoomNotches * notches < 0)
                    zoomNotches = 0;

                zoomNotches += notches;
                while (zoomNotches >= 1) {
                    backend.increaseTextSize();
                    zoomNotches -= 1;
                }
                while (zoomNotches <= -1) {
                    backend.decreaseTextSize();
                    zoomNotches += 1;
                }
            }

            function scrollByWheel(wheel) {
                // High-resolution wheels report fractional notches; feed
                // those through the same animated path, like Chromium does
                // for every wheel-source event.
                var notches = wheel.angleDelta.y / 120;
                if (notches === 0)
                    return;

                if (wheelScroll.running) {
                    wheelScroll.retarget(clampContentY(wheelScroll.targetY - notches * wheelStep));
                    return;
                }

                var target = clampContentY(contentY - notches * wheelStep);
                if (target !== contentY)
                    wheelScroll.begin(contentY, target, wheelDuration(target - contentY), 0);
            }

            // Chromium's inverse-delta duration: 200ms for a single notch,
            // ramping down to 100ms once 480px are outstanding.
            function wheelDuration(delta) {
                var pixels = Math.abs(delta) / win.textScale;
                return Math.max(6, Math.min(12, 14 - pixels / 60)) / 60;
            }

            function clampContentY(y) {
                return Math.max(0, Math.min(Math.max(0, contentHeight - height), y));
            }

            // Whole device pixels keep natively hinted glyphs from
            // re-rasterizing mid-animation, which reads as shimmer.
            function snapToPixel(y) {
                return Math.round(y * Screen.devicePixelRatio) / Screen.devicePixelRatio;
            }

            // Jump to a position, abandoning any wheel animation still running.
            function scrollTo(y) {
                wheelScroll.stop();
                contentY = snapToPixel(y);
            }

            // Keep the editing caret within the viewport so writing past the
            // bottom edge scrolls the page along with the text.
            function ensureCursorVisible() {
                var margin = win.editorFontPixelSize * 2;
                var cursorTop = editor.y + editor.cursorRectangle.y;
                var cursorBottom = cursorTop + editor.cursorRectangle.height;
                var maxContentY = Math.max(0, contentHeight - height);

                if (cursorBottom + margin > contentY + height)
                    scrollTo(Math.min(maxContentY, cursorBottom + margin - height));
                else if (cursorTop - margin < contentY)
                    scrollTo(Math.max(0, cursorTop - margin));
            }

            TextEdit {
                id: editor
                objectName: "sourceEditor"
                x: Math.round((editorFlick.width - width) / 2)
                // The resting position counts from the window's top edge, so
                // take back the top inset the Flickable already adds.
                y: Math.max(0, Math.max(42, Math.round(win.height * 0.05)) - win.footerHeight)
                width: win.editorWidth
                height: Math.max(editorFlick.height - y - 96, implicitHeight + 20)
                text: ""
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                selectByMouse: true
                persistentSelection: true
                activeFocusOnPress: true
                color: win.textColor
                selectedTextColor: win.selectionTextColor
                selectionColor: win.selectionFill
                font.family: backend.editorFont
                font.pixelSize: win.editorFontPixelSize
                font.weight: Font.Normal
                // Native rendering hints glyphs to the pixel grid, which is
                // crispest at whole scale factors but misplaces and unevenly
                // rasterizes glyphs at fractional ones (and goes stale when
                // the compositor delivers the fractional scale after the
                // first frame). Fall back to Qt's scalable renderer there.
                renderType: Screen.devicePixelRatio % 1 === 0 ? TextEdit.NativeRendering : TextEdit.QtRendering
                cursorDelegate: Rectangle {
                    width: 1
                    color: win.textColor
                }
                onCursorRectangleChanged: editorFlick.ensureCursorVisible()
                onCursorPositionChanged: {
                    // Arrows step over a fold; anything else landing in one opens it.
                    var landing = backend.stepOverFold(win.lastCaret, cursorPosition);
                    if (landing >= 0 && selectionStart === selectionEnd) {
                        win.lastCaret = landing;
                        cursorPosition = landing;
                        return;
                    }
                    if (landing === -2)
                        backend.unfoldAt(cursorPosition);
                    win.lastCaret = cursorPosition;
                    backend.setCaretPosition(cursorPosition);
                    if (win.outlineOpen)
                        win.caretLine = backend.lineAt(cursorPosition);
                    win.updateSlash();
                    win.updateCompletion(false);
                }
                onFontChanged: backend.documentFontChanged()
                // Fold arrows follow lines that wrap anew or grow with the zoom.
                onWidthChanged: ++win.foldLayout
                onContentHeightChanged: ++win.foldLayout

                // The document's own characters, where `text` turns non-breaking
                // spaces into spaces; read this for text that is written back.
                function rawText() {
                    return backend.documentText();
                }

                // One edit command, so a single undo takes the change back.
                function replaceText(start, end, replacement) {
                    backend.replaceRange(start, end, replacement);
                }

                function replaceSelectionWith(replacement) {
                    EditorMutations.replaceRange(editor, selectionStart, selectionEnd, replacement);
                }

                // Wraps the selection in \command{…}, or takes it out of one
                // it is already in; with nothing selected it opens an empty
                // one to type into.
                function wrapCommand(command) {
                    forceActiveFocus();
                    var start = selectionStart;
                    var end = selectionEnd;
                    var all = rawText();
                    var opening = "\\" + command + "{";
                    if (all.slice(start - opening.length, start) === opening && all.charAt(end) === "}") {
                        var inner = all.slice(start, end);
                        EditorMutations.replaceRange(editor, start - opening.length, end + 1, inner,
                                                     0, inner.length);
                        return;
                    }
                    var selected = all.slice(start, end);
                    if (selected.indexOf(opening) === 0 && selected.charAt(selected.length - 1) === "}") {
                        var unwrapped = selected.slice(opening.length, -1);
                        EditorMutations.replaceRange(editor, start, end, unwrapped, 0, unwrapped.length);
                        return;
                    }
                    EditorMutations.replaceRange(editor, start, end, opening + selected + "}",
                                                 opening.length, opening.length + selected.length);
                }

                // \url{…} for an address on the clipboard alone, \href{…}{…}
                // around selected text, with the caret on what is left to fill in.
                function insertLink() {
                    forceActiveFocus();
                    var start = selectionStart;
                    var end = selectionEnd;
                    var selected = rawText().slice(start, end);
                    var url = backend.clipboardUrl();
                    if (selected.length === 0 && url.length > 0) {
                        EditorMutations.replaceRange(editor, start, end, "\\url{" + url + "}");
                        return;
                    }
                    var label = selected.length > 0 ? selected : qsTr("link text");
                    var target = url.length > 0 ? url : "https://";
                    var link = "\\href{" + target + "}{" + label + "}";
                    if (url.length === 0)
                        EditorMutations.replaceRange(editor, start, end, link, 6, 6 + target.length);
                    else
                        EditorMutations.replaceRange(editor, start, end, link,
                                                     link.length - 1 - label.length, link.length - 1);
                }

                // A new line keeps the indentation of the one above. In a list
                // it starts the next \item, and an empty \item ends the list;
                // after \begin{name} it writes the \end{name} below, unless the
                // document already closes it.
                function smartReturn(softBreak) {
                    var start = selectionStart;
                    var end = selectionEnd;
                    var docText = text;
                    var lineStart = start > 0 ? docText.lastIndexOf("\n", start - 1) + 1 : 0;
                    var line = rawText().slice(lineStart, start);
                    var indent = line.match(/^[ \t]*/)[0];
                    if (softBreak || backend.insideVerbatim(start)) {
                        replaceSelectionWith("\n" + (softBreak ? "" : indent));
                        return;
                    }
                    var item = line.match(/^([ \t]*)\\item(\[[^\]]*\])?[ \t]*(.*)$/);
                    if (item) {
                        if (item[3].length === 0 && !item[2]) {
                            EditorMutations.replaceRange(editor, lineStart, end, item[1]);
                            return;
                        }
                        replaceSelectionWith("\n" + item[1] + "\\item ");
                        return;
                    }
                    var begin = line.match(/\\begin\{([^}]+)\}(\[[^\]]*\]|\{[^}]*\})*\s*$/);
                    if (begin && end === start) {
                        var name = begin[1];
                        var all = rawText();
                        var opened = all.split("\\begin{" + name + "}").length - 1;
                        var closed = all.split("\\end{" + name + "}").length - 1;
                        if (opened > closed) {
                            var first = /^(itemize|enumerate|description)$/.test(name) ? "\\item " : "";
                            var body = "\n" + indent + "  " + first;
                            replaceSelectionWith(body + "\n" + indent + "\\end{" + name + "}");
                            cursorPosition = start + body.length;
                            return;
                        }
                    }
                    replaceSelectionWith("\n" + indent);
                }

                // Tab and Shift+Tab move every line a selection touches two
                // spaces in or out; Shift+Tab alone moves the caret's line out.
                function indentLines(outdent) {
                    var docText = text;
                    var multiLine = docText.slice(selectionStart, selectionEnd).indexOf("\n") >= 0;
                    if (!multiLine && !outdent)
                        return false;
                    var start = selectionStart > 0 ? docText.lastIndexOf("\n", selectionStart - 1) + 1 : 0;
                    var end = docText.indexOf("\n", Math.max(start, selectionEnd - 1));
                    if (end < 0)
                        end = docText.length;
                    var lines = rawText().slice(start, end).split("\n");
                    var moved = lines.map(function(line) {
                        if (outdent)
                            return line.replace(/^( {1,2}|\t)/, "");
                        return /\S/.test(line) ? "  " + line : line;
                    });
                    var joined = moved.join("\n");
                    var forward = cursorPosition === selectionEnd;
                    var from = Math.max(start, selectionStart + moved[0].length - lines[0].length);
                    var to = Math.max(from, selectionEnd + joined.length - (end - start));
                    replaceText(start, end, joined);
                    if (from === to)
                        cursorPosition = from;
                    else
                        select(forward ? from : to, forward ? to : from);
                    return true;
                }

                function pasteClipboardAsPlainText() {
                    // An image, or image files, become a figure.
                    if (win.insertImages(backend.pasteImage(selectionStart)))
                        return;
                    var pastedText = backend.clipboardText();
                    if (pastedText.length > 0)
                        replaceSelectionWith(pastedText);
                }

                function moveCursorVisibly(direction) {
                    if (selectionStart !== selectionEnd) {
                        cursorPosition = direction > 0 ? selectionEnd : selectionStart;
                        return;
                    }

                    var pos = backend.cursorPositionStep(cursorPosition, direction);
                    cursorPosition = Math.max(0, Math.min(length, pos));
                }

                function movePage(direction, extendSelection) {
                    var pageStep = Math.max(win.editorFontPixelSize,
                                            editorFlick.height - win.editorFontPixelSize * 2);
                    var rect = cursorRectangle;
                    var targetY = rect.y + rect.height / 2 + direction * pageStep;
                    var target = positionAt(rect.x, Math.max(0, targetY));
                    if (extendSelection)
                        moveCursorSelection(target, TextEdit.SelectCharacters);
                    else
                        cursorPosition = target;
                }

                Keys.priority: Keys.BeforeItem
                Keys.onPressed: function(event) {
                    if (completeMenu.opened) {
                        if (event.key === Qt.Key_Down || event.key === Qt.Key_Up) {
                            completeMenu.move(event.key === Qt.Key_Down ? 1 : -1);
                            event.accepted = true;
                            return;
                        }
                        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                                || event.key === Qt.Key_Tab) {
                            completeMenu.chooseCurrent();
                            event.accepted = true;
                            return;
                        }
                        if (event.key === Qt.Key_Escape) {
                            win.completeDismissed = win.completeStart;
                            win.closeCompletion();
                            event.accepted = true;
                            return;
                        }
                    }
                    // The slash menu is steered from here, as typing never
                    // leaves the editor while it is open.
                    if (win.slashStart >= 0 && slashMenu.opened) {
                        if (event.key === Qt.Key_Down || event.key === Qt.Key_Up) {
                            slashMenu.move(event.key === Qt.Key_Down ? 1 : -1);
                            event.accepted = true;
                            return;
                        }
                        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                                || event.key === Qt.Key_Tab) {
                            slashMenu.chooseCurrent();
                            event.accepted = true;
                            return;
                        }
                    }
                    if (win.slashStart >= 0 && event.key === Qt.Key_Escape) {
                        win.closeSlash();
                        event.accepted = true;
                        return;
                    }
                    // The "/" itself is written as usual; the menu then reads
                    // what follows it.
                    if (event.text === "/"
                            && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))
                            && !backend.insideVerbatim(selectionStart)
                            && SlashCommands.opensMenuAfter(
                                   selectionStart > 0 ? getText(selectionStart - 1, selectionStart) : "")) {
                        win.openSlash(selectionStart);
                    }

                    var pasteKey = (event.key === Qt.Key_V)
                        && (event.modifiers & Qt.ControlModifier)
                        && !(event.modifiers & (Qt.AltModifier | Qt.MetaModifier | Qt.ShiftModifier));
                    var shiftInsert = (event.key === Qt.Key_Insert)
                        && (event.modifiers & Qt.ShiftModifier)
                        && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier));
                    if (pasteKey || shiftInsert) {
                        pasteClipboardAsPlainText();
                        event.accepted = true;
                        return;
                    }

                    var pageKey = event.key === Qt.Key_PageDown || event.key === Qt.Key_PageUp;
                    var documentEdgeKey = (event.key === Qt.Key_Home || event.key === Qt.Key_End)
                        && (event.modifiers & Qt.ControlModifier);
                    if (pageKey || documentEdgeKey)
                        scrollLinger.restart();

                    var returnKey = event.key === Qt.Key_Return || event.key === Qt.Key_Enter;
                    var commandModifier = event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier);
                    if (returnKey && !commandModifier) {
                        smartReturn(event.modifiers & Qt.ShiftModifier);
                        event.accepted = true;
                    } else if (event.matches(StandardKey.MoveToNextChar)) {
                        moveCursorVisibly(1);
                        event.accepted = true;
                    } else if (event.matches(StandardKey.MoveToPreviousChar)) {
                        moveCursorVisibly(-1);
                        event.accepted = true;
                    } else if (!commandModifier
                               && (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab)
                               && indentLines(event.key === Qt.Key_Backtab
                                                  || (event.modifiers & Qt.ShiftModifier))) {
                        event.accepted = true;
                    } else if (!commandModifier
                               && (event.key === Qt.Key_PageDown || event.key === Qt.Key_PageUp)) {
                        movePage(event.key === Qt.Key_PageDown ? 1 : -1,
                                 event.modifiers & Qt.ShiftModifier);
                        event.accepted = true;
                    }
                }

                onTextChanged: {
                    hoveredLinkUrl = "";
                    win.updateSlash();
                    // Once the caret has followed the edit.
                    Qt.callLater(win.updateCompletion, true);
                    foldTimer.restart();
                    if (win.outlineOpen)
                        outlineTimer.restart();
                    if (win.searchUpdating)
                        return;
                    var contentChanged = backend.editorTextChanged();
                    if (win.searchOpen && contentChanged && !win.searchReplacing)
                        win.updateSearch(false);
                }

                Text {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    // Wraps like the text would in a narrow column.
                    wrapMode: Text.Wrap
                    text: "% " + qsTr("Start writing, or press Ctrl+T for a template")
                    visible: editor.length === 0 && !editor.activeFocus
                    color: win.mutedColor
                    font.family: editor.font.family
                    font.pixelSize: editor.font.pixelSize
                    font.weight: editor.font.weight
                }

                property string hoveredLinkUrl: ""
                property real linkHoverX: 0
                property real linkHoverY: 0

                // positionAt() snaps to the nearest caret, even past the end of a
                // line, so only count a character the pointer is inside: the one
                // on either side of that caret, whichever way the text runs.
                function linkUrlUnder(x, y) {
                    var caret = positionAt(x, y);
                    for (var position = Math.max(0, caret - 1);
                         position <= caret && position < length; ++position) {
                        var box = positionToRectangle(position);
                        var next = positionToRectangle(position + 1);
                        // A hidden marker has no width; only a line's last
                        // character needs an estimate.
                        var edge = next.y === box.y
                            ? next.x : box.x + writerFontMetrics.averageCharacterWidth;
                        if (y >= box.y && y < box.y + box.height
                                && x >= Math.min(box.x, edge) && x < Math.max(box.x, edge))
                            return backend.linkUrlAt(position);
                    }
                    return "";
                }

                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.NoButton
                    hoverEnabled: true
                    cursorShape: Qt.IBeamCursor
                    onPositionChanged: (mouse) => {
                        editor.linkHoverX = mouse.x;
                        editor.linkHoverY = mouse.y;
                        editor.hoveredLinkUrl = editor.linkUrlUnder(mouse.x, mouse.y);
                    }
                    onExited: editor.hoveredLinkUrl = ""
                }

                ToolTip {
                    visible: editor.hoveredLinkUrl.length > 0
                    x: editor.linkHoverX + 12
                    y: editor.linkHoverY + 20
                    contentItem: Label {
                        objectName: "linkTooltipText"
                        // A destination is document text; AutoText would render
                        // one that looks like HTML instead of showing it.
                        textFormat: Text.PlainText
                        text: editor.hoveredLinkUrl
                        font.family: backend.editorFont
                        font.pixelSize: win.scaledSize(12)
                        elide: Text.ElideMiddle
                    }
                    width: Math.min(implicitWidth, win.width - 32)
                }

                SlashMenu {
                    id: slashMenu
                    objectName: "slashMenu"
                    textScale: win.textScale
                    fontFamily: backend.editorFont
                    panelColor: win.panelColor
                    textColor: win.textColor
                    mutedColor: win.mutedColor
                    highlightColor: backend.themeAccent
                    highlightTextColor: backend.themeAccentForeground
                    onChosen: function(snippet) { win.acceptSlash(snippet); }
                    onClosed: {
                        // Pressing outside closes it; that ends the command too.
                        if (win.slashStart >= 0 && !editor.activeFocus)
                            win.slashStart = -1;
                    }
                }

                SlashMenu {
                    id: completeMenu
                    objectName: "completeMenu"
                    width: scaledSize(440)
                    textScale: win.textScale
                    fontFamily: backend.editorFont
                    panelColor: win.panelColor
                    textColor: win.textColor
                    mutedColor: win.mutedColor
                    highlightColor: backend.themeAccent
                    highlightTextColor: backend.themeAccentForeground
                    onChosen: function(item) { win.acceptCompletion(item); }
                    onClosed: {
                        // Pressing outside closes it for this argument.
                        if (win.completeStart >= 0 && !editor.activeFocus)
                            win.completeDismissed = win.completeStart;
                    }
                }

                Component.onCompleted: {
                    backend.attachDocument(textDocument);
                    forceActiveFocus();
                }
            }

            // Fold arrows in the margin left of the text, and a pill after a
            // folded line saying how much it hides.
            Repeater {
                model: win.foldList

                Item {
                    id: fold
                    required property var modelData
                    readonly property rect lineBox: {
                        win.foldLayout;
                        return editor.positionToRectangle(modelData.position);
                    }
                    readonly property rect endBox: {
                        win.foldLayout;
                        return editor.positionToRectangle(modelData.lineEnd);
                    }
                    visible: !modelData.hidden
                    x: editor.x - width - win.scaledSize(6)
                    y: editor.y + lineBox.y
                    width: win.scaledSize(18)
                    height: lineBox.height

                    Text {
                        objectName: "foldArrow"
                        anchors.centerIn: parent
                        // One chevron, turned down while open.
                        text: "›"
                        rotation: fold.modelData.folded ? 0 : 90
                        color: fold.modelData.folded ? backend.themeAccent : win.mutedColor
                        opacity: fold.modelData.folded || arrowHover.hovered ? 1 : 0.5
                        font.family: backend.editorFont
                        font.weight: Font.DemiBold
                        font.pixelSize: Math.round(fold.lineBox.height * 0.75)
                    }

                    HoverHandler {
                        id: arrowHover
                        cursorShape: Qt.PointingHandCursor
                    }

                    TapHandler {
                        onTapped: backend.toggleFold(fold.modelData.start)
                    }

                    Rectangle {
                        objectName: "foldPill"
                        visible: fold.modelData.folded
                        x: editor.x + fold.endBox.x + win.scaledSize(8) - fold.x
                        anchors.verticalCenter: parent.verticalCenter
                        width: pillText.implicitWidth + win.scaledSize(14)
                        height: Math.round(fold.lineBox.height * 0.72)
                        radius: height / 2
                        color: pillHover.hovered ? Qt.alpha(backend.themeAccent, 0.3) : Qt.alpha(win.textColor, 0.08)

                        Text {
                            id: pillText
                            anchors.centerIn: parent
                            text: qsTr("⋯ %n lines", "", fold.modelData.end - fold.modelData.start)
                            color: win.mutedColor
                            font.family: backend.editorFont
                            font.pixelSize: win.scaledSize(11)
                        }

                        HoverHandler {
                            id: pillHover
                            cursorShape: Qt.PointingHandCursor
                        }

                        TapHandler {
                            onTapped: backend.toggleFold(fold.modelData.start)
                        }
                    }
                }
            }
        }

        // The PDF down the right side, from the start.
        Loader {
            id: pdfLoader
            objectName: "pdfLoader"
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.bottomMargin: win.footerHeight
            width: win.pdfWidth
            active: win.pdfOpen
            visible: win.pdfOpen
            source: "PdfPane.qml"
            onLoaded: {
                item.source = Qt.binding(function() { return backend.build.pdfUrl; });
                item.revision = Qt.binding(function() { return backend.build.pdfRevision; });
                item.buildState = Qt.binding(function() { return backend.build.state; });
                item.errors = Qt.binding(function() { return backend.build.errors; });
                item.issues = Qt.binding(function() { return backend.build.issues; });
                item.warningCount = Qt.binding(function() { return backend.build.warningCount; });
                item.checkCount = Qt.binding(function() { return backend.build.checkCount; });
                item.warningColor = Qt.binding(function() { return backend.themePalette.yellow || "#e5c07b"; });
                item.hasFile = Qt.binding(function() { return win.currentFilePath().length > 0; });
                item.textScale = Qt.binding(function() { return win.textScale; });
                item.scrollFactor = Qt.binding(function() { return backend.touchpadScrollFactor; });
                item.fontFamily = Qt.binding(function() { return backend.editorFont; });
                item.pageColor = Qt.binding(function() { return win.panelColor; });
                item.textColor = Qt.binding(function() { return win.textColor; });
                item.mutedColor = Qt.binding(function() { return win.mutedColor; });
                item.accentColor = Qt.binding(function() { return backend.themeAccent; });
                item.errorColor = Qt.binding(function() { return backend.themePalette.red || "#e06c75"; });
                item.borderColor = Qt.binding(function() { return Qt.alpha(win.textColor, 0.08); });
                item.errorActivated.connect(win.showError);
                item.inverseRequested.connect(win.showPdfPlace);
                item.engineChoice = Qt.binding(function() { return backend.build.engineChoice; });
                item.detectedEngine = Qt.binding(function() { return backend.build.detectedEngine; });
                item.compileFromScratchRequested.connect(function() {
                    if (backend.modified)
                        backend.save();
                    backend.build.compileFromScratch();
                });
                item.engineRequested.connect(function(engine) { backend.build.chooseEngine(engine); });
            }

            // Drag the left edge to give the PDF more or less of the width.
            MouseArea {
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                x: -3
                width: 7
                cursorShape: Qt.SizeHorCursor
                onPositionChanged: function(mouse) {
                    var x = mapToItem(null, mouse.x, 0).x - (win.sideOpen ? win.treeWidth : 0);
                    win.pdfShare = Math.max(0.2, Math.min(0.8, 1 - x / win.contentAreaWidth));
                }
            }
        }

        Loader {
            id: treeLoader
            objectName: "treeLoader"
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: win.outlineOpen ? outlineLoader.top : parent.bottom
            anchors.bottomMargin: win.outlineOpen ? 0 : win.footerHeight
            width: win.treeWidth
            active: false
            visible: win.treeOpen
            source: "FileTree.qml"
            onLoaded: {
                item.fileModel = backend.fileModel;
                item.rootPath = Qt.binding(function() { return backend.treeRoot; });
                item.gitFiles = Qt.binding(function() { return backend.gitFiles; });
                item.mainFile = Qt.binding(function() { return backend.build.mainFile; });
                item.chosenMainFiles = Qt.binding(function() { return backend.build.chosenMainFiles; });
                item.currentFile = Qt.binding(function() {
                    return backend.fileUrl.toString().length > 0 && backend.fileUrl.toString().indexOf("file://") === 0
                        ? decodeURIComponent(backend.fileUrl.toString().slice(7)) : "";
                });
                item.textScale = Qt.binding(function() { return win.textScale; });
                item.fontFamily = Qt.binding(function() { return backend.editorFont; });
                item.panelColor = Qt.binding(function() { return win.panelColor; });
                item.textColor = Qt.binding(function() { return win.textColor; });
                item.mutedColor = Qt.binding(function() { return win.mutedColor; });
                item.accentColor = Qt.binding(function() { return backend.themeAccent; });
                item.borderColor = Qt.binding(function() { return Qt.alpha(win.textColor, 0.08); });
                item.addedColor = Qt.binding(function() { return backend.themePalette.green || "#7fbf7f"; });
                item.modifiedColor = Qt.binding(function() { return backend.themePalette.yellow || "#e5c07b"; });
                item.deletedColor = Qt.binding(function() { return backend.themePalette.red || "#e06c75"; });
                item.renamedColor = Qt.binding(function() { return backend.themePalette.blue || "#61afef"; });
                item.fileActivated.connect(function(path) {
                    if (backend.opensHere(path))
                        win.requestOpen("file://" + path);
                    else
                        Qt.openUrlExternally("file://" + path);
                });
                item.leaveRequested.connect(win.focusContent);
            }
        }

        Loader {
            id: outlineLoader
            objectName: "outlineLoader"
            anchors.left: parent.left
            anchors.bottom: parent.bottom
            anchors.bottomMargin: win.footerHeight
            width: win.treeWidth
            height: win.treeOpen ? Math.round((parent.height - win.footerHeight) * 0.45)
                                 : parent.height - win.footerHeight
            active: win.outlineOpen
            visible: win.outlineOpen
            source: "OutlinePane.qml"
            onLoaded: {
                item.headings = Qt.binding(function() { return win.outlineHeadings; });
                item.currentFile = Qt.binding(function() { return win.currentFilePath(); });
                item.currentLine = Qt.binding(function() { return win.caretLine; });
                item.divided = Qt.binding(function() { return win.treeOpen; });
                item.textScale = Qt.binding(function() { return win.textScale; });
                item.fontFamily = Qt.binding(function() { return backend.editorFont; });
                item.panelColor = Qt.binding(function() { return win.panelColor; });
                item.textColor = Qt.binding(function() { return win.textColor; });
                item.mutedColor = Qt.binding(function() { return win.mutedColor; });
                item.accentColor = Qt.binding(function() { return backend.themeAccent; });
                item.borderColor = Qt.binding(function() { return Qt.alpha(win.textColor, 0.08); });
                item.headingActivated.connect(win.showError);
                item.leaveRequested.connect(win.focusContent);
            }
        }

        Loader {
            id: terminalLoader
            objectName: "terminalLoader"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: win.sideOpen ? win.treeWidth : 0
            anchors.rightMargin: win.pdfWidth
            anchors.bottomMargin: win.footerHeight
            height: win.terminalHeight
            active: false
            visible: win.terminalOpen
            source: "TerminalPane.qml"
            onLoaded: {
                item.workingDirectory = backend.terminalDirectory;
                item.fontFamily = backend.terminalFont;
                item.fontPixelSize = Qt.binding(function() { return win.scaledSize(14); });
                item.pageColor = Qt.binding(function() { return win.pageColor; });
                item.borderColor = Qt.binding(function() { return Qt.alpha(win.textColor, 0.12); });
                // Typing exit closes the pane, and the next Ctrl+J starts over.
                item.finished.connect(function() {
                    win.terminalOpen = false;
                    terminalLoader.active = false;
                    win.focusContent();
                });
            }

            // Drag the top edge to make the terminal taller or shorter.
            MouseArea {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                height: 6
                cursorShape: Qt.SizeVerCursor
                property real startY: 0
                property int startHeight: 0
                onPressed: function(mouse) {
                    startY = mapToItem(null, 0, mouse.y).y;
                    startHeight = win.terminalHeight;
                }
                onPositionChanged: function(mouse) {
                    var y = mapToItem(null, 0, mouse.y).y;
                    win.terminalHeight = Math.max(win.scaledSize(80),
                        Math.min(win.height - win.footerHeight * 2 - win.scaledSize(120),
                                 startHeight + startY - y));
                }
            }
        }

        TipsPanel {
            id: tipsPanel
            textScale: win.textScale
            fontFamily: backend.editorFont
            panelColor: win.panelColor
            textColor: win.textColor
            mutedColor: win.mutedColor
            highlightColor: backend.themeAccent
            highlightTextColor: backend.themeAccentForeground
            containerWidth: win.width
            containerHeight: win.height
            onChosen: function(body) { win.insertTip(body); }
            onClosed: win.focusContent()
        }

        SymbolPalette {
            id: symbolPalette
            textScale: win.textScale
            fontFamily: backend.editorFont
            panelColor: win.panelColor
            textColor: win.textColor
            mutedColor: win.mutedColor
            highlightColor: backend.themeAccent
            highlightTextColor: backend.themeAccentForeground
            containerWidth: win.width
            containerHeight: win.height
            onChosen: function(symbol) { win.insertSymbol(symbol); }
            onClosed: win.focusContent()
        }

        GitPanel {
            id: gitPanel
            textScale: win.textScale
            fontFamily: backend.editorFont
            summary: backend.gitSummary
            panelColor: win.panelColor
            textColor: win.textColor
            mutedColor: win.mutedColor
            highlightColor: backend.themeAccent
            highlightTextColor: backend.themeAccentForeground
            containerWidth: win.width
            containerHeight: win.height
            onChosen: function(command, caretBack) { win.runInTerminal(command, caretBack); }
            onClosed: {
                if (!win.terminalFocused)
                    win.focusContent();
            }
        }

        Row {
            id: footerStatus
            anchors.left: parent.left
            anchors.bottom: parent.bottom
            anchors.leftMargin: 12
            anchors.bottomMargin: 10
            spacing: win.scaledSize(12)

            // Brighter while there are unsaved changes, as in Plain.
            FooterIconButton {
                objectName: "saveButton"
                iconName: "save"
                size: win.scaledSize(16)
                iconColor: backend.modified ? win.textColor : win.mutedColor
                opacity: backend.modified ? 0.9 : 0.55
                tooltip: qsTr("Save")
                tooltipColor: win.panelColor
                tooltipTextColor: win.textColor
                onClicked: backend.save()
            }

            FooterIconButton {
                objectName: "openButton"
                iconName: "open"
                size: win.scaledSize(16)
                iconColor: win.mutedColor
                opacity: 0.55
                tooltip: qsTr("Open")
                tooltipColor: win.panelColor
                tooltipTextColor: win.textColor
                onClicked: backend.openDialog()
            }

            FooterIconButton {
                id: fontButton
                objectName: "fontButton"
                iconName: "font"
                size: win.scaledSize(16)
                iconColor: win.mutedColor
                opacity: 0.55
                // Its tooltip would sit on the list it just opened.
                tooltip: fontPicker.opened ? "" : qsTr("Font")
                tooltipColor: win.panelColor
                tooltipTextColor: win.textColor
                onClicked: fontPicker.opened ? fontPicker.close() : fontPicker.open()
            }

            FooterIconButton {
                objectName: "widthButton"
                iconName: "width"
                size: win.scaledSize(16)
                iconColor: win.mutedColor
                opacity: 0.55
                tooltip: qsTr("Text Width")
                tooltipColor: win.panelColor
                tooltipTextColor: win.textColor
                onClicked: backend.cycleColumnWidth()
            }

            FooterIconButton {
                objectName: "pdfButton"
                iconName: "preview"
                size: win.scaledSize(16)
                iconColor: win.pdfOpen ? win.textColor : win.mutedColor
                opacity: win.pdfOpen ? 0.9 : 0.55
                tooltip: qsTr("PDF")
                tooltipColor: win.panelColor
                tooltipTextColor: win.textColor
                onClicked: win.togglePdf()
            }

            Label {
                text: backend.status
                color: win.mutedColor
                opacity: 0.55
                font.family: "IBM Plex Mono"
                font.pixelSize: win.scaledSize(11)
                visible: text !== ""
                elide: Text.ElideRight
                width: Math.min(360, win.width / 3)
                anchors.verticalCenter: parent.verticalCenter
            }
        }

        FontPicker {
            id: fontPicker
            objectName: "fontPicker"
            // Parented to its button, so a press on the button is not a press
            // outside that closes it only for the click to open it again.
            parent: fontButton
            // A popup is not mirrored with its parent, so it opens towards the
            // window's middle from the footer's end it sits at.
            x: Qt.application.layoutDirection === Qt.RightToLeft ? fontButton.width - width + 8 : -8
            y: -height - 10
            width: win.scaledSize(320)
            maximumHeight: Math.min(win.scaledSize(440), win.height - 80)
            fonts: backend.availableFonts
            currentFont: backend.editorFont
            defaultFont: "IBM Plex Mono"
            textScale: win.textScale
            panelColor: win.panelColor
            textColor: win.textColor
            mutedColor: win.mutedColor
            highlightColor: backend.themeAccent
            onFontChosen: function(family) { backend.editorFont = family; }
            onClosed: editor.forceActiveFocus()
        }

        Label {
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: 12
            anchors.bottomMargin: 10
            text: qsTr("%n Words", "", backend.wordCount)
            color: win.mutedColor
            opacity: 0.75
            font.family: "IBM Plex Mono"
            font.pixelSize: win.scaledSize(11)
        }


        Pane {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.topMargin: 12
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            height: win.scaledSize(win.replaceOpen ? 104 : 56)
            visible: win.searchOpen
            z: 10
            leftPadding: 16
            rightPadding: 8
            topPadding: 0
            bottomPadding: 0
            Material.elevation: 8
            // Reaches here from either field or the buttons beside them.
            Keys.onEscapePressed: function(event) {
                win.closeSearch();
                event.accepted = true;
            }

            background: Rectangle {
                radius: 9
                color: win.panelColor
            }

            RowLayout {
                anchors.fill: parent
                spacing: 8

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    TextInput {
                        id: searchField
                        objectName: "searchField"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        height: win.replaceOpen ? parent.height / 2 : parent.height
                        verticalAlignment: TextInput.AlignVCenter
                        selectByMouse: true
                        activeFocusOnTab: true
                        color: win.textColor
                        selectionColor: win.selectionFill
                        selectedTextColor: win.selectionTextColor
                        font.pixelSize: win.scaledSize(17)
                        clip: true
                        onTextChanged: searchDelay.restart()
                        Keys.onReturnPressed: function(event) {
                            win.moveSearch((event.modifiers & Qt.ShiftModifier) ? -1 : 1);
                            event.accepted = true;
                        }
                    }

                    TextInput {
                        id: replaceField
                        objectName: "replaceField"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: parent.height / 2
                        visible: win.replaceOpen
                        verticalAlignment: TextInput.AlignVCenter
                        selectByMouse: true
                        activeFocusOnTab: true
                        clip: true
                        color: win.textColor
                        selectionColor: win.selectionFill
                        selectedTextColor: win.selectionTextColor
                        font.pixelSize: win.scaledSize(17)
                        Keys.onReturnPressed: replaceCurrentButton.clicked()
                    }

                    Label {
                        anchors.verticalCenter: replaceField.verticalCenter
                        text: qsTr("Replace with")
                        visible: win.replaceOpen && replaceField.text.length === 0
                        color: win.mutedColor
                        font.pixelSize: win.scaledSize(17)
                    }

                    Label {
                        anchors.verticalCenter: searchField.verticalCenter
                        text: qsTr("Find")
                        visible: searchField.text.length === 0
                        color: win.mutedColor
                        font.pixelSize: win.scaledSize(17)
                    }
                }

                Label {
                    Layout.preferredWidth: win.scaledSize(58)
                    Layout.fillHeight: true
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    text: win.searchMatches.length === 0
                        ? "0/0"
                        : (win.searchMatchIndex + 1) + "/" + win.searchMatches.length
                    color: win.darkMode ? win.textColor : "#62635f"
                    font.pixelSize: win.scaledSize(16)
                }

                Button {
                    id: replaceCurrentButton
                    objectName: "replaceButton"
                    visible: win.replaceOpen
                    text: qsTr("Replace")
                    onClicked: {
                        win.flushSearch();
                        if (win.searchMatchIndex < 0) return;
                        var start = win.searchMatches[win.searchMatchIndex];
                        var inserted;
                        win.searchReplacing = true;
                        try {
                            inserted = EditorMutations.replaceRange(editor, start,
                                                                    start + searchField.text.length,
                                                                    replaceField.text);
                        } finally {
                            win.searchReplacing = false;
                        }
                        // Carry on past what was just written, so a replacement
                        // the query also matches is not found again.
                        win.searchMatches = backend.searchMatches(searchField.text);
                        win.searchMatchIndex = win.matchAtOrAfter(start + inserted.length);
                        win.showSearchMatch(true);
                    }
                }

                Button {
                    objectName: "replaceAllButton"
                    visible: win.replaceOpen
                    text: qsTr("All")
                    onClicked: {
                        win.flushSearch();
                        var query = searchField.text;
                        if (query.length === 0 || win.searchMatches.length === 0) return;
                        backend.replaceAll(query, replaceField.text);
                    }
                }

                Rectangle {
                    Layout.preferredWidth: 1
                    Layout.preferredHeight: 34
                    color: win.darkMode ? "#6f6f62" : "#d5d56e"
                }

                SearchIconButton {
                    iconName: "up"
                    iconColor: win.darkMode ? win.textColor : "#62635f"
                    onClicked: win.moveSearch(-1)
                }

                SearchIconButton {
                    iconName: "down"
                    iconColor: win.darkMode ? win.textColor : "#62635f"
                    onClicked: win.moveSearch(1)
                }

                SearchIconButton {
                    iconName: "close"
                    iconColor: win.darkMode ? win.textColor : "#62635f"
                    onClicked: win.closeSearch()
                }
            }
        }
    }

    Component.onCompleted: {
        var geometry = backend.windowGeometry();
        if (geometry.x >= 0) x = geometry.x;
        if (geometry.y >= 0) y = geometry.y;
        width = geometry.width;
        height = geometry.height;
        if (geometry.maximized) showMaximized();
    }

    Component.onDestruction: {
        if (lastWindowVisibility !== Window.FullScreen)
            backend.saveWindowGeometry(x, y, width, height, lastWindowVisibility === Window.Maximized);
    }

}
