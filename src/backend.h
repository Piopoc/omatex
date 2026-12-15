#pragma once

#include <QModelIndex>
#include <QObject>
#include <QPointer>
#include <QByteArray>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <memory>

#include "gitstatus.h"
#include "latexbuild.h"
#include "latexproject.h"

class LatexHighlighter;
class QFont;
class QQuickItem;
class QTextBlock;
class QTextDocument;
class QWindow;
class QLockFile;
class QFileSystemModel;
class QProcess;

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QUrl fileUrl READ fileUrl NOTIFY fileUrlChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY fileUrlChanged)
    Q_PROPERTY(bool modified READ modified NOTIFY modifiedChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(int wordCount READ wordCount NOTIFY wordCountChanged)
    Q_PROPERTY(bool darkMode READ darkMode WRITE setDarkMode NOTIFY darkModeChanged)
    Q_PROPERTY(qreal textScale READ textScale NOTIFY textScaleChanged)
    Q_PROPERTY(QString themeBackground READ themeBackground NOTIFY themeColorsChanged)
    Q_PROPERTY(QString themeForeground READ themeForeground NOTIFY themeColorsChanged)
    Q_PROPERTY(QString themeAccent READ themeAccent NOTIFY themeColorsChanged)
    Q_PROPERTY(QString themeAccentForeground READ themeAccentForeground NOTIFY themeColorsChanged)
    Q_PROPERTY(QString themeSelection READ themeSelection NOTIFY themeColorsChanged)
    Q_PROPERTY(QString themeSelectionForeground READ themeSelectionForeground NOTIFY themeColorsChanged)
    Q_PROPERTY(QString themePanelBackground READ themePanelBackground NOTIFY themeColorsChanged)
    Q_PROPERTY(QString themeMath READ themeMath NOTIFY themeColorsChanged)
    // The theme's terminal colours by name: red, green, yellow, blue.
    Q_PROPERTY(QVariantMap themePalette READ themePalette NOTIFY themeColorsChanged)
    Q_PROPERTY(int columnChars READ columnChars NOTIFY columnCharsChanged)
    // How far the text moves for each pixel two fingers move on a
    // touchpad; editor/touchpadScrollFactor in the settings, 2 by default.
    Q_PROPERTY(qreal touchpadScrollFactor READ touchpadScrollFactor CONSTANT)
    // The folder the file tree shows: the repository the file is in, or its
    // own folder; empty for a document never saved.
    Q_PROPERTY(QString treeRoot READ treeRoot NOTIFY treeRootChanged)
    Q_PROPERTY(bool inGitRepo READ inGitRepo NOTIFY treeRootChanged)
    // Absolute path to its git code, folders included; see GitStatus.
    Q_PROPERTY(QVariantMap gitFiles READ gitFiles NOTIFY gitChanged)
    Q_PROPERTY(QVariantMap gitSummary READ gitSummary NOTIFY gitChanged)
    Q_PROPERTY(QObject *fileModel READ fileModel CONSTANT)
    // Builds the PDF; see LatexBuild.
    Q_PROPERTY(QObject *build READ build CONSTANT)
    // Where the terminal starts: the saved file's folder, or empty.
    Q_PROPERTY(QString terminalDirectory READ terminalDirectory NOTIFY fileUrlChanged)
    Q_PROPERTY(QString terminalFont READ terminalFont CONSTANT)
    Q_PROPERTY(QString editorFont READ editorFont WRITE setEditorFont NOTIFY editorFontChanged)
    Q_PROPERTY(QStringList availableFonts READ availableFonts CONSTANT)

public:
    explicit Backend(QObject *parent = nullptr);
    ~Backend() override;

    void setParentWindow(QWindow *window);

    QUrl fileUrl() const { return m_fileUrl; }
    QString fileName() const;

    bool modified() const { return m_modified; }
    QString status() const { return m_status; }
    int wordCount() const { return m_wordCount; }
    bool darkMode() const { return m_darkMode; }
    void setDarkMode(bool darkMode);
    // What the desktop asks for, times what the user asked for on top of it.
    qreal textScale() const { return m_desktopTextScale * m_textZoom; }
    void setDesktopTextScale(qreal textScale);
    QString themeBackground() const { return m_themeBackground; }
    QString themeForeground() const { return m_themeForeground; }
    QString themeAccent() const { return m_themeAccent; }
    QString themeAccentForeground() const { return readableOn(m_themeAccent); }
    QString themeSelection() const { return m_themeSelection; }
    QString themePanelBackground() const { return m_themePanelBackground; }
    QString themeSelectionForeground() const { return m_themeSelectionForeground; }
    QString themeMath() const { return m_themeMath; }
    QVariantMap themePalette() const { return m_themePalette; }
    // How many characters a line of text may hold; 0 runs the window's width.
    int columnChars() const { return m_columnChars; }
    static QVariantList parseSnippets(const QByteArray &json);
    qreal touchpadScrollFactor() const;
    QString treeRoot() const { return m_treeRoot; }
    bool inGitRepo() const { return !m_repoRoot.isEmpty(); }
    QVariantMap gitFiles() const { return m_gitFiles; }
    QVariantMap gitSummary() const;
    QObject *fileModel();
    LatexBuild *build() { return &m_build; }
    QString terminalDirectory() const;
    QString terminalFont() const;
    // The commands the git panel offers for a state, best first, each
    // {command, description, caretBack}: caretBack is how far the caret
    // steps back from the end, into the quotes of a commit message.
    // fileArgument is the open file as the terminal names it, or empty.
    static QVariantList gitSuggestions(const GitStatus::State &state,
                                       const QString &fileArgument, const QString &fileCode);
    // A Konsole colour scheme from an Omarchy theme's foot.ini, or empty
    // when it names no colours.
    static QString terminalColorScheme(const QString &footIni);
    // Holds QMLTermWidget/color-schemes/Omarchy.colorscheme; added to the
    // QML import path, it is where the terminal finds the theme.
    static QString terminalImportPath();
    QString editorFont() const { return m_editorFont; }
    void setEditorFont(const QString &family);
    QStringList availableFonts() const;
    static QString defaultEditorFont();
    static QStringList selectableFontFamilies(const QStringList &families);
    static int countWords(const QString &text);
    static QString normalizedLinkUrl(const QString &clipboardText);
    static QString suggestedFileName(const QString &text);
    static QString untitledName();
    static QString tomlValue(const QString &text);
    static QString readableOn(const QString &color);
    static QFont printFont(const QFont &editorFont, qreal screenDpi);

    Q_INVOKABLE void attachDocument(QObject *textDocument);
    Q_INVOKABLE void openDialog();
    Q_INVOKABLE QString suggestedOpenDirectory() const;
    Q_INVOKABLE void open(const QUrl &url);
    void openOrStartFile(const QUrl &url);
    Q_INVOKABLE void save();
    Q_INVOKABLE void saveAsDialog();
    Q_INVOKABLE void saveAs(const QUrl &url);
    Q_INVOKABLE void setStatus(const QString &status);
    Q_INVOKABLE void discardRecovery();
    Q_INVOKABLE void reloadFromDisk();
    Q_INVOKABLE void keepExternalVersion();
    Q_INVOKABLE void increaseTextSize();
    Q_INVOKABLE void decreaseTextSize();
    Q_INVOKABLE void resetTextSize();
    Q_INVOKABLE void holdAutoSave(bool held);
    Q_INVOKABLE void cycleColumnWidth();
    // The slash commands: the built-in ones, then the user's own from
    // ~/.config/omatex/snippets.json, which replace any of the same trigger.
    Q_INVOKABLE QVariantList snippets() const;
    // Reads `git status` again, off the UI thread; gitChanged follows when
    // anything moved.
    Q_INVOKABLE void refreshGit();
    Q_INVOKABLE QVariantList gitCommands() const;
    // Whether a file in the tree opens here rather than in another app.
    Q_INVOKABLE bool opensHere(const QString &path) const;
    Q_INVOKABLE bool isDirectory(const QString &path) const;
    // The file model's index for a path, and the path at an index.
    Q_INVOKABLE QModelIndex fileIndex(const QString &path);
    Q_INVOKABLE QString filePathAt(const QModelIndex &index);
    Q_INVOKABLE void newWindow();
    Q_INVOKABLE QString clipboardUrl() const;
    Q_INVOKABLE QString clipboardText() const;
    Q_INVOKABLE QString documentText() const { return currentDocumentText(); }
    Q_INVOKABLE bool editorTextChanged();
    Q_INVOKABLE void setCaretPosition(int position);
    Q_INVOKABLE QString linkUrlAt(int position) const;
    Q_INVOKABLE int cursorPositionStep(int position, int direction) const;
    Q_INVOKABLE void setSearchHighlight(const QString &query, int currentMatchStart);
    Q_INVOKABLE QVariantList searchMatches(const QString &query) const;
    Q_INVOKABLE void replaceRange(int start, int end, const QString &text);
    Q_INVOKABLE void replaceAll(const QString &query, const QString &replacement);
    Q_INVOKABLE bool insideVerbatim(int position) const;
    // The argument being completed at a caret: {kind, start, query}, or an
    // empty map outside \ref{}, \cite{}, \begin{}, \input{} and the like.
    Q_INVOKABLE QVariantMap completionContext(int position) const;
    // Reads the project again (only the files that changed) before a menu.
    Q_INVOKABLE void refreshCompletions();
    Q_INVOKABLE QVariantList completions(const QString &kind, const QString &query) const;
    // Tips for where the caret is: {place, title, tips: [{command,
    // description, body}]}, body written as a snippet with {{cursor}}.
    Q_INVOKABLE QVariantMap latexTips(int position) const;
    Q_INVOKABLE bool insideMath(int position) const;
    // The project's sections in reading order, the main file's \input
    // files followed: {level (from 0, the highest used), title, file, line}.
    Q_INVOKABLE QVariantList outline() const;
    // The line a position is on, counted from 1.
    Q_INVOKABLE int lineAt(int position) const;
    // Images for the document, put in a figures folder next to the main
    // file: {body (a figure to write at position, its caption at
    // {{cursor}}), paths, status} or {error}. pasteImage gives {} when the
    // clipboard holds text, which pastes as ever.
    Q_INVOKABLE QVariantMap pasteImage(int position);
    Q_INVOKABLE QVariantMap importImages(const QVariantList &urls, int position);
    // What to write for images at paths relative to the main file: whole
    // figures, or just the pictures when already inside one.
    static QString figureBody(const QStringList &paths, bool inFigure, bool lineBefore, bool lineAfter);

    // Folding hides lines of the text without changing it: {start, end,
    // kind, folded} for each environment and section that can fold, lines
    // counted from 1, start + 1 … end hidden when folded.
    Q_INVOKABLE QVariantList foldRanges() const;
    Q_INVOKABLE bool toggleFold(int line);
    // Folds the innermost range around a position; gives where the caret
    // goes, the end of the line left in sight, or -1 when nothing folds.
    Q_INVOKABLE int foldAt(int position);
    // Shows the hidden lines around a position, or folded under its line.
    Q_INVOKABLE bool unfoldAt(int position);
    Q_INVOKABLE void unfoldAll();
    // Where a caret moving from one position to another should land: past
    // a fold when it stepped one character in from a line beside it; -1 when the
    // target is in sight, -2 when it is hidden and the fold should open,
    // as for a search or a jump.
    Q_INVOKABLE int stepOverFold(int from, int to) const;
    static QVariantList tipsFor(const QString &place);
    Q_INVOKABLE QVariantMap windowGeometry() const;
    Q_INVOKABLE void saveWindowGeometry(int x, int y, int width, int height, bool maximized);
    Q_INVOKABLE void documentFontChanged();

public slots:
    // The untitled name follows the language.
    void retranslate();

signals:
    void fileUrlChanged();
    void modifiedChanged();
    void statusChanged();
    void wordCountChanged();
    void darkModeChanged();
    void textScaleChanged();
    void themeColorsChanged();
    void editorFontChanged();
    void columnCharsChanged();
    void treeRootChanged();
    void gitChanged();
    void saveFailed();
    void openDialogRequested();
    // Lines were hidden or shown: the editor redraws.
    void foldsChanged();
    void saveDialogRequested(const QUrl &suggestedUrl);
    void saveSucceeded();
    void fileOpened();
    void externalChangeDetected(bool deleted, bool locallyModified);

private:
    friend class OmatexTest;

    void loadDocumentText(const QString &text);
    qreal steppedTextZoom(int direction) const;
    void setTextZoom(qreal zoom);
    void setFileUrl(const QUrl &url);
    void setModified(bool modified);
    void saveTo(const QUrl &url);
    QUrl suggestedSaveUrl() const;
    QString currentDocumentText() const;
    void setWordCount(int words);
    void refreshWordCount();
    void scheduleWordCount();
    void applyDocumentTypography();
    void reapplyTypographyToChange();
    void scheduleRecovery();
    void writeRecovery();
    void scheduleAutoSave();
    void autoSave();
    void suspendAutoSave();
    void restoreRecovery();
    void clearRecovery();
    bool diskMatchesKnownContents() const;
    void reportExternalChange(bool deleted);
    void setKnownFileContents(const QByteArray &contents, const QString &text);
    void clearKnownFileContents();
    void unwatchFiles();
    void watchCurrentFile();
    void checkWatchedFile();
    void loadOmarchyTheme();
    void watchOmarchyTheme();

    QUrl m_fileUrl;
    bool m_modified = false;
    QString m_status;
    int m_wordCount = 0;
    bool m_darkMode = true;
    // The desktop's light/dark setting, used when the Omarchy theme names none.
    bool m_systemDarkMode = true;
    qreal m_desktopTextScale = 1.0;
    qreal m_textZoom = 1.0;
    bool m_loading = false;
    bool m_formattingTypography = false;
    int m_lastChangePos = 0;
    int m_lastChangeAdded = 0;
    QTimer m_wordCountTimer;
    // Counting a large document stalls typing, so counts run on a worker
    // thread. A load outdates the count in flight, and its result is dropped.
    QFutureWatcher<int> m_wordCountWatcher;
    bool m_wordCountStale = false;
    bool m_wordCountAgain = false;
    QTimer m_recoveryTimer;
    QTimer m_autoSaveTimer;
    QFileSystemWatcher m_fileWatcher;
    QTimer m_fileCheckTimer;
    bool m_fileMissing = false;
    QPointer<QTextDocument> m_document;
    QPointer<QWindow> m_parentWindow;
    QPointer<LatexHighlighter> m_highlighter;
    int m_caretPosition = 0;
    QString m_lastDocumentText;
    QByteArray m_lastKnownFileContents;
    QString m_lastKnownFileText;
    bool m_hasKnownFileContents = false;
    bool m_autoSaveSuspended = false;
    bool m_autoSaveHeld = false;
    QString m_recoveryPath;
    std::unique_ptr<QLockFile> m_recoveryLock;

    QString m_themeBackground;
    QString m_themeForeground;
    QString m_themeAccent;
    QString m_themeSelection;
    QString m_themePanelBackground;
    QString m_themeSelectionForeground;
    QString m_themeMath;
    QVariantMap m_themePalette;
    int m_columnChars = 65;
    void updateTreeRoot();
    void updateIssueLines();
    void setLinesVisible(int first, int last, bool visible);
    bool showHiddenRun(const QTextBlock &inside);
    // The editor keeps its own drawing of the text: a margin change has
    // it lay out and draw again, height included. That change reaches
    // contentsChange as an edit of everything, which must not open folds.
    void redrawFolds();
    QPointer<QQuickItem> m_editorItem;
    bool m_redrawingFolds = false;
    void writeTerminalScheme();
    QString m_repoRoot;
    QString m_treeRoot;
    GitStatus::State m_gitState;
    QVariantMap m_gitFiles;
    QPointer<QProcess> m_gitProcess;
    bool m_gitAgain = false;
    QFileSystemModel *m_fileModel = nullptr;
    LatexBuild m_build;
    LatexProject m_project;
    QString m_editorFont;
    QFileSystemWatcher m_themeWatcher;
    QTimer m_themeReloadTimer;
};
