#include "backend.h"

#include <QClipboard>
#include <QtConcurrent/QtConcurrentRun>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QProcessEnvironment>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QMimeData>
#include <QProcess>
#include <QPrintDialog>
#include <QPrinter>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QRegularExpression>
#include <QScreen>
#include <QSettings>
#include <functional>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QImageReader>
#include <QDateTime>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QTextBlock>
#include <QTextBlockFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextStream>
#include <QUrl>
#include <QVariantMap>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <iterator>

#include "latexhighlighter.h"

constexpr qreal typoraLineHeightPercent = 140;

static QTextBlockFormat lineHeightFormat() {
    QTextBlockFormat format;
    format.setLineHeight(typoraLineHeightPercent, QTextBlockFormat::ProportionalHeight);
    return format;
}
const QString lastSaveDirectorySetting = QStringLiteral("file/lastSaveDirectory");
const QString textZoomSetting = QStringLiteral("text/zoom");

// The user's own text size, multiplied onto the desktop's text scale.
// Browser-sized steps, with a wider range for small and large displays.
constexpr qreal textZoomSteps[] = {0.5, 0.67, 0.75, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0};
constexpr int textZoomStepCount = int(std::size(textZoomSteps));

const QString editorFontSetting = QStringLiteral("editor/font");
const QString columnCharsSetting = QStringLiteral("editor/columnChars");

// The widths the text column steps through, in characters; 0 is the whole
// window. 65 is where Omatex started, a comfortable line for prose.
constexpr int columnWidthSteps[] = {65, 85, 110, 0};

// Noto ships a separate family per script, which buries every other font in
// the picker. Offer only the core Latin families; the rest still serve as
// fallbacks for whatever scripts a document contains.
const QStringList keptNotoFamilies = {QStringLiteral("Noto Sans"),
                                      QStringLiteral("Noto Sans Mono"),
                                      QStringLiteral("Noto Serif")};

// Fontconfig's generic aliases just point at another listed family.
const QStringList genericFontAliases = {QStringLiteral("Monospace"), QStringLiteral("Mono"),
                                        QStringLiteral("Sans Serif"), QStringLiteral("Sans"),
                                        QStringLiteral("Serif"), QStringLiteral("System-ui")};

// Symbol fonts often claim Latin coverage because they map their glyphs onto
// ASCII, so they can only be told apart by name. D050000L is URW's Dingbats.
const QRegularExpression symbolFontName(
    QStringLiteral("symbol|dingbat|emoji|icon|awesome|^D050000L$"),
    QRegularExpression::CaseInsensitiveOption);

namespace {

// A shade of `from` carried part of the way towards `to`.
QColor blend(const QColor &from, const QColor &to, qreal amount) {
    return QColor::fromRgbF(from.redF() + (to.redF() - from.redF()) * amount,
                            from.greenF() + (to.greenF() - from.greenF()) * amount,
                            from.blueF() + (to.blueF() - from.blueF()) * amount);
}

struct DecodedFile {
    QByteArray contents;
    QString text;
    bool savesUnchanged = false;
};

// Strips carriage returns to match QIODevice::Text (sharing the buffer when
// none exist), decodes UTF-8 once, and reports whether saving back as plain
// UTF-8 would preserve every byte on disk.
DecodedFile decodeFileContents(const QByteArray &raw) {
    const bool hasCarriageReturn = raw.contains('\r');
    QByteArray contents = raw;
    if (hasCarriageReturn)
        contents.replace("\r", "");
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    QString text = decoder.decode(contents);
    const bool hasBom = raw.startsWith("\xEF\xBB\xBF");
    return {std::move(contents), std::move(text),
            !hasCarriageReturn && !hasBom && !decoder.hasError()};
}

enum class WordCharKind { Other, Joiner, Word, Cjk };

// Characters with Script=Common whose Unicode Script_Extensions include Han,
// Hiragana, or Katakana (e.g. U+30FC "ー" in "コーヒー"), matching PCRE2's
// (?=[\p{L}\p{N}])[\p{Han}\p{Hiragana}\p{Katakana}].
bool isCjkCommonLetterOrNumber(char32_t cp) {
    return cp == 0x3006 || (cp >= 0x3031 && cp <= 0x3035) || cp == 0x303C || cp == 0x30FC
        || (cp >= 0x3192 && cp <= 0x3195) || (cp >= 0x3220 && cp <= 0x3229)
        || (cp >= 0x3280 && cp <= 0x3289) || cp == 0xFF70
        || cp == 0xFF9E || cp == 0xFF9F || (cp >= 0x1D360 && cp <= 0x1D371);
}

WordCharKind classifyWordChar(char32_t cp) {
    if (cp < 0x80) {
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9'))
            return WordCharKind::Word;
        if (cp == '\'' || cp == '-')
            return WordCharKind::Joiner;
        return WordCharKind::Other;
    }
    if (!QChar::isLetterOrNumber(cp))
        return WordCharKind::Other;
    const QChar::Script script = QChar::script(cp);
    if (script == QChar::Script_Han || script == QChar::Script_Hiragana
            || script == QChar::Script_Katakana || isCjkCommonLetterOrNumber(cp))
        return WordCharKind::Cjk;
    return WordCharKind::Word;
}

char32_t decodeCodePoint(const QChar *data, qsizetype size, qsizetype &index) {
    const char16_t unit = data[index++].unicode();
    if (QChar::isHighSurrogate(unit) && index < size && data[index].isLowSurrogate())
        return QChar::surrogateToUcs4(unit, data[index++].unicode());
    return unit;
}

}

QString Backend::normalizedLinkUrl(const QString &clipboardText) {
    QString candidate = clipboardText.trimmed();
    static const QRegularExpression lineBreakRe(QStringLiteral("[\\r\\n]"));
    const int lineBreak = candidate.indexOf(lineBreakRe);
    if (lineBreak >= 0)
        candidate = candidate.left(lineBreak).trimmed();

    if (candidate.isEmpty())
        return {};

    if (candidate.startsWith(QStringLiteral("www."), Qt::CaseInsensitive))
        candidate.prepend(QStringLiteral("https://"));

    static const QRegularExpression schemeRe(
        QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*:"));
    if (!schemeRe.match(candidate).hasMatch())
        return {};

    const QUrl url(candidate);
    if (!url.isValid() || url.scheme().isEmpty())
        return {};

    const QString scheme = url.scheme().toLower();
    const bool webUrl = scheme == QStringLiteral("http")
        || scheme == QStringLiteral("https")
        || scheme == QStringLiteral("ftp");
    if (webUrl && url.host().isEmpty())
        return {};

    if (!webUrl && scheme != QStringLiteral("mailto"))
        return {};

    return url.toString();
}

Backend::Backend(QObject *parent) : QObject(parent) {
    // A settings file truncated by a crash reads back as an empty value, and
    // both that and a NaN would clamp to the smallest size rather than fall
    // back to the default.
    bool zoomOk = false;
    const qreal storedZoom = QSettings().value(textZoomSetting, 1.0).toDouble(&zoomOk);
    m_textZoom = zoomOk && storedZoom > 0 ? qBound(textZoomSteps[0], storedZoom,
                                                   textZoomSteps[textZoomStepCount - 1])
                                          : 1.0;

    const QString savedFont = QSettings().value(editorFontSetting).toString();
    m_editorFont = !savedFont.isEmpty() && QFontDatabase::hasFamily(savedFont)
        ? savedFont
        : defaultEditorFont();

    bool columnOk = false;
    const int storedColumn = QSettings().value(columnCharsSetting, 65).toInt(&columnOk);
    if (columnOk && std::find(std::begin(columnWidthSteps), std::end(columnWidthSteps),
                              storedColumn) != std::end(columnWidthSteps))
        m_columnChars = storedColumn;

    const QString stateDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(stateDirectory);
    // Claim an orphaned snapshot before taking an empty slot. This ensures a
    // crash in window 2 is still recovered even if window 1 exited normally.
    for (int pass = 0; pass < 2 && !m_recoveryLock; ++pass) {
        for (int slot = 0; slot < 100; ++slot) {
            const QString base = QDir(stateDirectory).filePath(
                QStringLiteral("recovery-%1").arg(slot));
            const bool snapshotExists = QFileInfo::exists(base + QStringLiteral(".json"));
            if ((pass == 0) != snapshotExists)
                continue;
            auto lock = std::make_unique<QLockFile>(base + QStringLiteral(".lock"));
            if (lock->tryLock()) {
                m_recoveryPath = base + QStringLiteral(".json");
                m_recoveryLock = std::move(lock);
                break;
            }
        }
    }
    m_wordCountTimer.setSingleShot(true);
    m_wordCountTimer.setInterval(120);
    connect(&m_wordCountTimer, &QTimer::timeout, this, &Backend::refreshWordCount);
    connect(&m_wordCountWatcher, &QFutureWatcher<int>::finished, this, [this] {
        if (!m_wordCountStale)
            setWordCount(m_wordCountWatcher.result());
        if (m_wordCountAgain) {
            m_wordCountAgain = false;
            refreshWordCount();
        }
    });
    m_recoveryTimer.setSingleShot(true);
    m_recoveryTimer.setInterval(750);
    connect(&m_recoveryTimer, &QTimer::timeout, this, &Backend::writeRecovery);
    m_autoSaveTimer.setSingleShot(true);
    m_autoSaveTimer.setInterval(500);
    connect(&m_autoSaveTimer, &QTimer::timeout, this, &Backend::autoSave);
    // The lines the last build complained about, marked in the editor.
    connect(&m_build, &LatexBuild::stateChanged, this, &Backend::updateIssueLines);
    // Tools that replace a file by removing it and writing it again leave it
    // briefly missing, so let the burst settle before deciding what happened.
    m_fileCheckTimer.setSingleShot(true);
    m_fileCheckTimer.setInterval(100);
    connect(&m_fileCheckTimer, &QTimer::timeout, this, &Backend::checkWatchedFile);
    connect(&m_fileWatcher, &QFileSystemWatcher::fileChanged, &m_fileCheckTimer,
            qOverload<>(&QTimer::start));
    connect(&m_fileWatcher, &QFileSystemWatcher::directoryChanged, &m_fileCheckTimer,
            qOverload<>(&QTimer::start));

    loadOmarchyTheme();
    watchOmarchyTheme();
    // Switching themes touches several watched paths in a row, and the theme
    // folder can be briefly missing, so reload once the burst has settled.
    m_themeReloadTimer.setSingleShot(true);
    m_themeReloadTimer.setInterval(100);
    connect(&m_themeReloadTimer, &QTimer::timeout, this, [this]() {
        loadOmarchyTheme();
        watchOmarchyTheme();
    });
    connect(&m_themeWatcher, &QFileSystemWatcher::fileChanged, &m_themeReloadTimer,
            qOverload<>(&QTimer::start));
    connect(&m_themeWatcher, &QFileSystemWatcher::directoryChanged, &m_themeReloadTimer,
            qOverload<>(&QTimer::start));
}

Backend::~Backend() {
    // A git status still running has nothing left to report to.
    if (m_gitProcess) {
        m_gitProcess->disconnect(this);
        m_gitProcess->kill();
        m_gitProcess->waitForFinished(500);
    }
}

void Backend::setParentWindow(QWindow *window) {
    m_parentWindow = window;
}

// The name an untitled document goes by, which a save suggests too.
QString Backend::untitledName() {
    return tr("Untitled") + QStringLiteral(".tex");
}

void Backend::retranslate() {
    emit fileUrlChanged();
}

QString Backend::fileName() const {
    if (!m_fileUrl.isValid() || m_fileUrl.isEmpty())
        return untitledName();

    if (m_fileUrl.isLocalFile()) {
        const QFileInfo info(m_fileUrl.toLocalFile());
        if (!info.fileName().isEmpty())
            return info.fileName();
    }

    const QString name = m_fileUrl.fileName();
    return name.isEmpty() ? untitledName() : name;
}

void Backend::setDarkMode(bool darkMode) {
    m_systemDarkMode = darkMode;
    loadOmarchyTheme();
}

void Backend::setDesktopTextScale(qreal textScale) {
    if (qFuzzyCompare(m_desktopTextScale, textScale))
        return;

    m_desktopTextScale = textScale;
    emit textScaleChanged();
}

void Backend::increaseTextSize() {
    setTextZoom(steppedTextZoom(1));
}

void Backend::decreaseTextSize() {
    setTextZoom(steppedTextZoom(-1));
}

void Backend::resetTextSize() {
    setTextZoom(1.0);
}

// The neighbouring rung, starting from whichever rung the current zoom sits
// closest to; the ends of the ladder hold.
qreal Backend::steppedTextZoom(int direction) const {
    int closest = 0;
    for (int step = 1; step < textZoomStepCount; ++step) {
        if (qAbs(textZoomSteps[step] - m_textZoom) < qAbs(textZoomSteps[closest] - m_textZoom))
            closest = step;
    }

    return textZoomSteps[qBound(0, closest + direction, textZoomStepCount - 1)];
}

void Backend::setTextZoom(qreal zoom) {
    if (qFuzzyCompare(m_textZoom, zoom))
        return;

    m_textZoom = zoom;
    QSettings().setValue(textZoomSetting, zoom);
    emit textScaleChanged();
}

void Backend::attachDocument(QObject *textDocument) {
    auto *quickDocument = qobject_cast<QQuickTextDocument *>(textDocument);
    if (!quickDocument || !quickDocument->textDocument()) {
        setStatus(tr("Could not attach the LaTeX highlighter."));
        return;
    }

    if (m_document)
        disconnect(m_document, &QTextDocument::contentsChange, this, nullptr);
    if (m_highlighter)
        delete m_highlighter.data();

    // Qt Quick draws only the visible part of a long text, but turns that on
    // only for text set through TextEdit.text, never through its document.
    if (auto *editor = qobject_cast<QQuickItem *>(quickDocument->parent())) {
        editor->setFlag(QQuickItem::ItemObservesViewport);
        m_editorItem = editor;
    }

    m_document = quickDocument->textDocument();
    m_lastDocumentText = currentDocumentText();
    m_highlighter = new LatexHighlighter(m_document);
    updateIssueLines();
    m_highlighter->setTheme(m_darkMode, m_themeBackground, m_themeForeground, m_themeAccent,
                            m_themePanelBackground, m_themeMath);

    connect(m_document, &QTextDocument::contentsChange, this,
            [this](int position, int, int charsAdded) {
                if (m_redrawingFolds)
                    return;
                // An edit in or next to hidden lines shows them: no change
                // goes unseen, and new lines never land amid hidden ones.
                if (m_document) {
                    bool shown = false;
                    QTextBlock block = m_document->findBlock(position);
                    const QTextBlock last = m_document->findBlock(position + charsAdded);
                    // New lines next to hidden ones would sit amid them.
                    if (block != last) {
                        const QTextBlock above = block.previous();
                        const QTextBlock below = last.next();
                        if (above.isValid() && !above.isVisible())
                            shown = showHiddenRun(above) || shown;
                        if (below.isValid() && !below.isVisible())
                            shown = showHiddenRun(below) || shown;
                    }
                    for (; block.isValid(); block = block.next()) {
                        if (!block.isVisible())
                            shown = showHiddenRun(block) || shown;
                        if (block == last)
                            break;
                    }
                    if (shown)
                        redrawFolds();
                }
                if (m_formattingTypography || m_loading)
                    return;
                m_lastChangePos = position;
                m_lastChangeAdded = charsAdded;
            });

    applyDocumentTypography();
    restoreRecovery();
}

void Backend::openDialog() {
    emit openDialogRequested();
}

QString Backend::suggestedOpenDirectory() const {
    if (m_fileUrl.isLocalFile()) {
        const QString folder = QFileInfo(m_fileUrl.toLocalFile()).absolutePath();
        if (QDir(folder).exists())
            return folder;
    }

    const QString savedDirectory = QSettings().value(lastSaveDirectorySetting).toString();
    if (!savedDirectory.isEmpty() && QDir(savedDirectory).exists())
        return savedDirectory;

    return QDir::homePath();
}

void Backend::open(const QUrl &url) {
    if (!url.isLocalFile()) {
        setStatus(tr("Only local files can be opened."));
        return;
    }

    const QString targetName = QFileInfo(url.toLocalFile()).fileName();
    QFile file(url.toLocalFile());
    if (!file.open(QIODevice::ReadOnly)) {
        setStatus(tr("Could not open %1.").arg(targetName));
        return;
    }

    const QByteArray raw = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        setStatus(tr("Could not open %1.").arg(targetName));
        return;
    }
    const DecodedFile decoded = decodeFileContents(raw);
    loadDocumentText(decoded.text);
    emit fileOpened();
    clearRecovery();
    setKnownFileContents(decoded.contents, decoded.text);
    m_autoSaveSuspended = false;
    setFileUrl(url);
    watchCurrentFile();
    setModified(false);
    if (decoded.savesUnchanged) {
        setStatus(tr("Opened %1").arg(fileName()));
    } else {
        // Saving writes UTF-8 with plain line endings, which would change
        // bytes this file holds. Leave that to an explicit save.
        suspendAutoSave();
        setStatus(tr("Opened %1. Auto-save is off to keep its encoding and line endings.")
                      .arg(fileName()));
    }
}

void Backend::save() {
    if (!m_fileUrl.isValid() || m_fileUrl.isEmpty()) {
        saveAsDialog();
        return;
    }

    saveTo(m_fileUrl);
}

void Backend::saveAsDialog() {
    emit saveDialogRequested(suggestedSaveUrl());
}

void Backend::saveAs(const QUrl &url) {
    saveTo(url);
}

void Backend::discardRecovery() {
    clearRecovery();
    // Discarded changes must never reach the file, even if the open or close
    // that follows fails and leaves them in the editor. Opening a file or an
    // explicit save lifts this.
    suspendAutoSave();
}

// A file named on the command line need not exist yet: `omatex new.tex`
// starts a blank document that the first save writes to that path. Opening
// from the file picker or reloading still requires the file to be there.
void Backend::openOrStartFile(const QUrl &requestedUrl) {
    // A relative path names a file in the directory Omatex was started
    // from; a recovery draft must not resolve it against another one later.
    const QFileInfo info(requestedUrl.toLocalFile());
    const QUrl url = requestedUrl.isLocalFile()
        ? QUrl::fromLocalFile(info.absoluteFilePath()) : requestedUrl;
    if (m_modified) {
        // A recovered draft fills this window; opening over it would lose it.
        setStatus(tr("Recovered unsaved changes; %1 was not opened.")
                      .arg(info.fileName()));
        return;
    }
    if (!url.isLocalFile() || info.exists() || !info.absoluteDir().exists()) {
        open(url);
        return;
    }

    loadDocumentText(QString());
    clearRecovery();
    // Nothing has been read, so no text counts as saved, and auto-save holds
    // off until an explicit save creates the file (see autoSave()).
    clearKnownFileContents();
    setFileUrl(url);
    watchCurrentFile();
    setModified(false);
    setStatus(tr("New file %1").arg(fileName()));
}

void Backend::reloadFromDisk() {
    if (m_fileUrl.isLocalFile())
        open(m_fileUrl);
}

void Backend::keepExternalVersion() {
    QFile file(m_fileUrl.toLocalFile());
    if (file.open(QIODevice::ReadOnly)) {
        const DecodedFile decoded = decodeFileContents(file.readAll());
        setKnownFileContents(decoded.contents, decoded.text);
        // Keeping our text over an edited file is a deliberate choice to
        // overwrite it, so auto-save may resume, unless saving would change
        // the file's encoding or line endings. A removed file stays removed
        // until the writer saves it again.
        m_autoSaveSuspended = !decoded.savesUnchanged;
    } else {
        clearKnownFileContents();
    }
    setModified(true);
    scheduleRecovery();
    scheduleAutoSave();
    watchCurrentFile();
    setStatus(tr("Kept your version"));
}

QFont Backend::printFont(const QFont &editorFont, qreal screenDpi) {
    // The editor sizes its font in pixels, which a printer takes as device dots.
    // Convert to points at the screen's DPI so the page matches the editor.
    QFont font = editorFont;
    if (font.pixelSize() <= 0)
        return font;

    const qreal dpi = screenDpi > 0.0 ? screenDpi : 96.0;
    font.setPointSizeF(font.pixelSize() * 72.0 / dpi);
    return font;
}


void Backend::newWindow() {
    const bool started = QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                                 QStringList());
    if (!started)
        setStatus(tr("Could not open a new window."));
}





void Backend::cycleColumnWidth() {
    const auto current = std::find(std::begin(columnWidthSteps), std::end(columnWidthSteps),
                                   m_columnChars);
    const auto next = current == std::end(columnWidthSteps) || std::next(current) == std::end(columnWidthSteps)
        ? std::begin(columnWidthSteps)
        : std::next(current);
    m_columnChars = *next;
    QSettings().setValue(columnCharsSetting, m_columnChars);
    emit columnCharsChanged();
    setStatus(m_columnChars > 0 ? tr("Text width: %1 characters").arg(m_columnChars)
                                : tr("Text width: full window"));
}

// Each snippet is {"trigger": "frac", "body": "$\\frac{{{cursor}}}{}$"},
// with an optional "label" for the menu. A trigger is one word; what does not
// fit the shape is skipped, so one typo costs one snippet, not the file.
QVariantList Backend::parseSnippets(const QByteArray &json) {
    QVariantList snippets;
    const QJsonDocument document = QJsonDocument::fromJson(json);
    const QJsonArray entries = document.array();
    static const QRegularExpression oneWord(QStringLiteral("^\\S+$"));
    for (const QJsonValue &entry : entries) {
        const QJsonObject object = entry.toObject();
        const QString trigger = object.value(QStringLiteral("trigger")).toString();
        const QJsonValue body = object.value(QStringLiteral("body"));
        if (!oneWord.match(trigger).hasMatch() || !body.isString())
            continue;
        const QString label = object.value(QStringLiteral("label")).toString();
        snippets.append(QVariantMap{{QStringLiteral("trigger"), trigger},
                                    {QStringLiteral("label"), label.isEmpty() ? trigger : label},
                                    {QStringLiteral("body"), body.toString()}});
    }
    return snippets;
}

QVariantList Backend::snippets() const {
    // {{cursor}} is where the caret lands; {{date}} and {{time}} are now.
    static const QByteArray builtIn = R"JSON([
      {"trigger": "doc",      "label": "Minimal document",   "body": "\\documentclass[11pt,a4paper]{article}\n\\usepackage[T1]{fontenc}\n\\usepackage[italian]{babel}\n\\usepackage{amsmath, amssymb}\n\\usepackage{graphicx}\n\\usepackage{hyperref}\n\n\\title{{{cursor}}}\n\\author{}\n\\date{\\today}\n\n\\begin{document}\n\\maketitle\n\n\\end{document}\n"},
      {"trigger": "slides",   "label": "Minimal slides",     "body": "\\documentclass{beamer}\n\\usepackage[T1]{fontenc}\n\\usepackage[italian]{babel}\n\\usepackage{amsmath, amssymb}\n\n\\title{{{cursor}}}\n\\author{}\n\\date{\\today}\n\n\\begin{document}\n\n\\frame{\\titlepage}\n\n\\begin{frame}{}\n\n\\end{frame}\n\n\\end{document}\n"},
      {"trigger": "sec",      "label": "Section",            "body": "\\section{{{cursor}}}\n"},
      {"trigger": "sub",      "label": "Subsection",         "body": "\\subsection{{{cursor}}}\n"},
      {"trigger": "ssub",     "label": "Subsubsection",      "body": "\\subsubsection{{{cursor}}}\n"},
      {"trigger": "math",     "label": "Inline math",        "body": "${{cursor}}$"},
      {"trigger": "eq",       "label": "Equation",           "body": "\\begin{equation}\n  {{cursor}}\n\\end{equation}"},
      {"trigger": "eqs",      "label": "Unnumbered equation","body": "\\[\n  {{cursor}}\n\\]"},
      {"trigger": "align",    "label": "Aligned equations",  "body": "\\begin{align}\n  {{cursor}} &= \\\\\n  &= \n\\end{align}"},
      {"trigger": "frac",     "label": "Fraction",           "body": "\\frac{{{cursor}}}{}"},
      {"trigger": "sum",      "label": "Sum",                "body": "\\sum_{i=1}^{n} {{cursor}}"},
      {"trigger": "int",      "label": "Integral",           "body": "\\int_{a}^{b} {{cursor}} \\, dx"},
      {"trigger": "lim",      "label": "Limit",              "body": "\\lim_{x \\to {{cursor}}} "},
      {"trigger": "matrix",   "label": "Matrix",             "body": "\\begin{pmatrix}\n  {{cursor}} & \\\\\n  & \n\\end{pmatrix}"},
      {"trigger": "cases",    "label": "Cases",              "body": "\\begin{cases}\n  {{cursor}} & \\text{if } \\\\\n  & \\text{otherwise}\n\\end{cases}"},
      {"trigger": "item",     "label": "Bulleted list",      "body": "\\begin{itemize}\n  \\item {{cursor}}\n\\end{itemize}"},
      {"trigger": "enum",     "label": "Numbered list",      "body": "\\begin{enumerate}\n  \\item {{cursor}}\n\\end{enumerate}"},
      {"trigger": "fig",      "label": "Figure",             "body": "\\begin{figure}[htbp]\n  \\centering\n  \\includegraphics[width=0.8\\linewidth]{{{cursor}}}\n  \\caption{}\\label{fig:}\n\\end{figure}"},
      {"trigger": "table",    "label": "Table",              "body": "\\begin{table}[htbp]\n  \\centering\n  \\begin{tabular}{lll}\n    \\hline\n    {{cursor}} &  &  \\\\\n    \\hline\n     &  &  \\\\\n    \\hline\n  \\end{tabular}\n  \\caption{}\\label{tab:}\n\\end{table}"},
      {"trigger": "code",     "label": "Code listing",       "body": "\\begin{verbatim}\n{{cursor}}\n\\end{verbatim}"},
      {"trigger": "begin",    "label": "Environment",        "body": "\\begin{{{cursor}}}\n\n\\end{}"},
      {"trigger": "bf",       "label": "Bold",               "body": "\\textbf{{{cursor}}}"},
      {"trigger": "it",       "label": "Italic",             "body": "\\emph{{{cursor}}}"},
      {"trigger": "ref",      "label": "Reference",          "body": "\\ref{{{cursor}}}"},
      {"trigger": "cite",     "label": "Citation",           "body": "\\cite{{{cursor}}}"},
      {"trigger": "link",     "label": "Link",               "body": "\\href{{{cursor}}}{}"},
      {"trigger": "foot",     "label": "Footnote",           "body": "\\footnote{{{cursor}}}"},
      {"trigger": "date",     "label": "Today's date",       "body": "{{date}}"}
    ])JSON";
    QVariantList merged = parseSnippets(builtIn);

    QFile file(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
               + QStringLiteral("/omatex/snippets.json"));
    if (!file.open(QIODevice::ReadOnly))
        return merged;
    const QVariantList own = parseSnippets(file.readAll());
    for (const QVariant &snippet : own) {
        const QString trigger = snippet.toMap().value(QStringLiteral("trigger")).toString();
        const auto same = std::find_if(merged.begin(), merged.end(), [&trigger](const QVariant &item) {
            return item.toMap().value(QStringLiteral("trigger")).toString() == trigger;
        });
        if (same != merged.end())
            *same = snippet;
        else
            merged.append(snippet);
    }
    return merged;
}

QString Backend::clipboardUrl() const {
    const QClipboard *clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return {};

    const QMimeData *mimeData = clipboard->mimeData();
    if (!mimeData)
        return {};

    if (mimeData->hasUrls()) {
        const QList<QUrl> urls = mimeData->urls();
        for (const QUrl &url : urls) {
            const QString normalized = normalizedLinkUrl(url.toString());
            if (!normalized.isEmpty())
                return normalized;
        }
    }

    if (!mimeData->hasText())
        return {};

    return normalizedLinkUrl(mimeData->text());
}

QString Backend::clipboardText() const {
    const QClipboard *clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return {};

    const QMimeData *mimeData = clipboard->mimeData();
    return mimeData && mimeData->hasText() ? mimeData->text() : QString();
}

bool Backend::editorTextChanged() {
    if (m_loading || m_formattingTypography)
        return false;

    const QString text = currentDocumentText();
    if (text == m_lastDocumentText)
        return false;
    m_lastDocumentText = text;

    reapplyTypographyToChange();

    scheduleWordCount();

    const QString &baseline = m_lastKnownFileText;
    // An empty baseline means a pristine untitled document, but only when there
    // is no file behind it. Once there is one, an unknown baseline is unknown
    // rather than empty, and emptying the editor is a change like any other.
    const bool baselineKnown = m_hasKnownFileContents
        || !m_fileUrl.isValid() || m_fileUrl.isEmpty();

    if (baselineKnown && text == baseline) {
        setModified(false);
        clearRecovery();
        if (m_hasKnownFileContents)
            setStatus(tr("Saved %1").arg(fileName()));
        else
            setStatus(QString());
    } else {
        setModified(true);
        setStatus(QString());
        scheduleRecovery();
        scheduleAutoSave();
    }

    return true;
}

void Backend::setCaretPosition(int position) {
    m_caretPosition = position;
}


QString Backend::linkUrlAt(int position) const {
    if (!m_document)
        return {};

    const int clamped = qBound(0, position, m_document->characterCount() - 1);
    const QTextBlock block = m_document->findBlock(clamped);
    if (!block.isValid())
        return {};

    return LatexHighlighter::urlAt(block.text(), clamped - block.position());
}

int Backend::cursorPositionStep(int position, int direction) const
{
    if (!m_document || direction == 0)
        return position;

    const int documentLength = m_document->characterCount() - 1;
    position = qBound(0, position, documentLength);

    if (direction > 0) {
        if (position >= documentLength)
            return documentLength;
    } else if (position <= 0) {
        return 0;
    }

    const QTextBlock block = m_document->findBlock(position);
    if (!block.isValid())
        return position;

    const int blockStart = block.position();
    const int blockTextLength = block.text().size();
    // A block's text excludes its paragraph separator, so this is the last
    // cursor position inside the block, just before the separator.
    const int blockEnd = blockStart + blockTextLength;

    if (direction > 0) {
        // The separator is the next valid cursor position past a block; the
        // layout only knows the block's own characters.
        if (position >= blockEnd)
            return position + 1;
    } else if (position <= blockStart) {
        return position - 1;
    }

    // A fresh layout over the block's own text is always in sync with the
    // document, unlike the document's display layout, whose text() cannot be
    // checked for staleness. Building lines is unnecessary for cursor
    // stepping and dominates the cost, so the layout is left unformatted.
    // QTextLayout steps by whole grapheme clusters, so surrogate pairs, skin
    // tone modifiers and ZWJ sequences are crossed in a single move.
    QTextLayout layout(block.text());
    const int local = position - blockStart;
    const int stepped = direction > 0
        ? layout.nextCursorPosition(local, QTextLayout::SkipCharacters)
        : layout.previousCursorPosition(local, QTextLayout::SkipCharacters);
    return blockStart + qBound(0, stepped, blockTextLength);
}

void Backend::setSearchHighlight(const QString &query, int currentMatchStart) {
    if (m_highlighter)
        m_highlighter->setSearch(query, currentMatchStart);
}

// Found by the highlighter's own matcher, so the offsets agree with what it
// paints, diacritics and all.
QVariantList Backend::searchMatches(const QString &query) const {
    QVariantList matches;
    if (query.isEmpty())
        return matches;
    for (const int start : LatexHighlighter::findMatches(currentDocumentText(), query))
        matches.append(start);
    return matches;
}

// One edit command, so a single undo takes the whole replacement back.
void Backend::replaceRange(int start, int end, const QString &text) {
    if (!m_document)
        return;
    const int last = m_document->characterCount() - 1;
    QTextCursor cursor(m_document);
    cursor.beginEditBlock();
    cursor.setPosition(qBound(0, start, last));
    cursor.setPosition(qBound(0, end, last), QTextCursor::KeepAnchor);
    cursor.insertText(text);
    cursor.endEditBlock();
}

// Replaces every match in one edit block, touching only the matched ranges so
// untouched blocks keep their layout and a single undo reverts them all.
void Backend::replaceAll(const QString &query, const QString &replacement) {
    if (!m_document || query.isEmpty())
        return;
    const QList<int> matches = LatexHighlighter::findMatches(currentDocumentText(), query);
    if (matches.isEmpty())
        return;

    QString normalized = replacement;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    const int queryLength = query.length();
    const int last = m_document->characterCount() - 1;
    QTextCursor cursor(m_document);
    cursor.beginEditBlock();
    for (qsizetype i = matches.size() - 1; i >= 0; --i) {
        const int start = qBound(0, matches.at(i), last);
        const int end = qBound(start, start + queryLength, last);
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);
        cursor.insertText(normalized);
    }
    cursor.endEditBlock();
}


QVariantMap Backend::windowGeometry() const {
    QSettings settings;
    const int width = settings.value(QStringLiteral("window/width"), 1280).toInt();
    const int height = settings.value(QStringLiteral("window/height"), 820).toInt();
    return {{QStringLiteral("x"), settings.value(QStringLiteral("window/x"), -1)},
            {QStringLiteral("y"), settings.value(QStringLiteral("window/y"), -1)},
            {QStringLiteral("width"), width > 0 ? width : 1280},
            {QStringLiteral("height"), height > 0 ? height : 820},
            {QStringLiteral("maximized"), settings.value(QStringLiteral("window/maximized"), false)}};
}

void Backend::saveWindowGeometry(int x, int y, int width, int height, bool maximized) {
    QSettings settings;
    if (!maximized) {
        settings.setValue(QStringLiteral("window/x"), x);
        settings.setValue(QStringLiteral("window/y"), y);
        settings.setValue(QStringLiteral("window/width"), width);
        settings.setValue(QStringLiteral("window/height"), height);
    }
    settings.setValue(QStringLiteral("window/maximized"), maximized);
}

QString Backend::defaultEditorFont() {
    return QStringLiteral("IBM Plex Mono");
}

void Backend::setEditorFont(const QString &family) {
    if (family.isEmpty() || family == m_editorFont)
        return;

    m_editorFont = family;
    QSettings().setValue(editorFontSetting, family);
    emit editorFontChanged();
}

QStringList Backend::availableFonts() const {
    // Leave out icon, emoji, and other symbol fonts, along with anything that
    // cannot set the Latin text the editor is written in.
    QStringList families;
    for (const QString &family : QFontDatabase::families(QFontDatabase::Latin)) {
        if (QFontDatabase::isPrivateFamily(family)
                || QFontDatabase::writingSystems(family).contains(QFontDatabase::Symbol))
            continue;
        families.append(family);
    }
    return selectableFontFamilies(families);
}

QStringList Backend::selectableFontFamilies(const QStringList &families) {
    QStringList selectable;
    static const QRegularExpression foundrySuffix(QStringLiteral("\\s*\\[[^\\]]*\\]$"));
    for (QString family : families) {
        // The same family from two foundries is listed as "Name [Foundry]".
        family.remove(foundrySuffix);
        if (family.startsWith(QStringLiteral("Noto ")) && !keptNotoFamilies.contains(family))
            continue;
        if (genericFontAliases.contains(family, Qt::CaseInsensitive)
                || family.contains(symbolFontName))
            continue;
        if (family == defaultEditorFont() || selectable.contains(family, Qt::CaseInsensitive))
            continue;
        selectable.append(family);
    }
    std::sort(selectable.begin(), selectable.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    selectable.prepend(defaultEditorFont());
    return selectable;
}

void Backend::documentFontChanged() {
    if (m_highlighter)
        m_highlighter->refreshFont();
}

void Backend::loadDocumentText(const QString &text) {
    if (!m_document) {
        setStatus(tr("Could not attach the LaTeX highlighter."));
        return;
    }

    // Inserting under the line height already set styles the text once, where
    // setPlainText and a typography pass after it would restyle it twice.
    if (m_highlighter)
        m_highlighter->clearCurrentMatch();
    m_loading = true;
    const bool undoEnabled = m_document->isUndoRedoEnabled();
    m_document->setUndoRedoEnabled(false);
    QTextCursor cursor(m_document);
    cursor.beginEditBlock();
    cursor.select(QTextCursor::Document);
    cursor.removeSelectedText();
    cursor.setBlockFormat(lineHeightFormat());
    cursor.insertText(text);
    cursor.endEditBlock();
    m_document->setUndoRedoEnabled(undoEnabled);
    m_lastDocumentText = text;
    m_loading = false;

    m_wordCountTimer.stop();
    m_wordCountStale = true;
    m_wordCountAgain = false;
    setWordCount(countWords(text));
}

void Backend::setFileUrl(const QUrl &url) {
    if (m_fileUrl == url)
        return;

    m_fileUrl = url;
    emit fileUrlChanged();
    updateTreeRoot();
    m_build.setSourceFile(url.isLocalFile() ? url.toLocalFile() : QString());
    updateIssueLines();
    m_build.request();
}

void Backend::setModified(bool modified) {
    if (m_modified == modified)
        return;

    m_modified = modified;
    emit modifiedChanged();
}

void Backend::setStatus(const QString &status) {
    if (m_status == status)
        return;

    m_status = status;
    emit statusChanged();
}

void Backend::saveTo(const QUrl &url) {
    if (!url.isLocalFile()) {
        setStatus(tr("Only local files can be saved."));
        emit saveFailed();
        return;
    }

    const QString targetName = QFileInfo(url.toLocalFile()).fileName();
    QSaveFile file(url.toLocalFile());
    // Without a temporary file beside it, as in a folder only the file itself
    // may be written in, write the file in place rather than fail.
    file.setDirectWriteFallback(true);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        setStatus(tr("Could not save %1.").arg(targetName));
        emit saveFailed();
        return;
    }

    const QString text = currentDocumentText();
    const QByteArray contents = text.toUtf8();
    file.write(contents);

    // QSaveFile commits by replacing the target. Stop watching the old inode
    // before that replacement so our own write is not classified as external.
    unwatchFiles();

    // commit() flushes, fsyncs, and atomically renames the temp file into place,
    // returning false (and leaving the original untouched) on any write error.
    if (!file.commit()) {
        watchCurrentFile();
        setStatus(tr("Could not write %1.").arg(targetName));
        emit saveFailed();
        return;
    }

    setKnownFileContents(contents, text);
    m_autoSaveSuspended = false;
    m_autoSaveTimer.stop();
    setFileUrl(url);
    watchCurrentFile();
    QSettings().setValue(lastSaveDirectorySetting,
                         QFileInfo(url.toLocalFile()).absolutePath());
    setModified(false);
    setStatus(tr("Saved %1").arg(fileName()));
    clearRecovery();
    emit saveSucceeded();
    m_build.request();
}

void Backend::scheduleRecovery() {
    m_recoveryTimer.start();
}

void Backend::scheduleAutoSave() {
    // Only auto-save documents with a file name. Untitled drafts are left to
    // manual save so auto-save never silently opens a file picker or creates a
    // file the writer did not name; crash recovery still covers them. A named
    // file that does not exist yet waits for an explicit save (see autoSave()).
    if (m_fileUrl.isLocalFile() && !m_autoSaveSuspended && !m_autoSaveHeld)
        m_autoSaveTimer.start();
}

void Backend::holdAutoSave(bool held) {
    m_autoSaveHeld = held;
    if (held)
        m_autoSaveTimer.stop();
    else if (m_modified)
        scheduleAutoSave();
}

void Backend::autoSave() {
    if (!m_modified || !m_fileUrl.isLocalFile() || m_autoSaveSuspended || m_autoSaveHeld)
        return;

    // Never write over a version we have not seen. The watcher normally
    // catches outside edits first, but it can miss some (or fire late), so
    // check the file itself right before replacing it.
    const bool exists = QFileInfo::exists(m_fileUrl.toLocalFile());
    if (!m_hasKnownFileContents) {
        // A removed file, a new one not yet saved, or a recovered draft whose
        // file was gone waits for an explicit save rather than being created.
        suspendAutoSave();
        if (exists)
            emit externalChangeDetected(false, m_modified);
        return;
    }
    if (!diskMatchesKnownContents()) {
        reportExternalChange(!exists);
        return;
    }

    saveTo(m_fileUrl);
}

void Backend::suspendAutoSave() {
    // Held until the writer reloads, keeps their version, or saves explicitly.
    m_autoSaveTimer.stop();
    m_autoSaveSuspended = true;
}

// Whether the file still holds what we last read or wrote, read as open()
// reads it so carriage returns compare equal.
bool Backend::diskMatchesKnownContents() const {
    if (!m_hasKnownFileContents)
        return false;
    QFile file(m_fileUrl.toLocalFile());
    return file.open(QIODevice::ReadOnly | QIODevice::Text)
        && file.readAll() == m_lastKnownFileContents;
}

void Backend::reportExternalChange(bool deleted) {
    // Whatever is on disk now, it is not what we last read, so the baseline is
    // unknown until the writer picks a version. A deletion counts: the old
    // text is not saved anywhere either.
    clearKnownFileContents();
    suspendAutoSave();
    emit externalChangeDetected(deleted, m_modified);
}

void Backend::setKnownFileContents(const QByteArray &contents, const QString &text) {
    m_lastKnownFileContents = contents;
    m_hasKnownFileContents = true;
    m_lastKnownFileText = text;
}

void Backend::clearKnownFileContents() {
    m_lastKnownFileContents.clear();
    m_hasKnownFileContents = false;
    m_lastKnownFileText.clear();
}

void Backend::writeRecovery() {
    if (!m_modified)
        return;
    const QString path = m_recoveryPath;
    if (path.isEmpty())
        return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return;
    const QJsonObject recovery{{QStringLiteral("fileUrl"), m_fileUrl.toString()},
                               {QStringLiteral("text"), currentDocumentText()}};
    file.write(QJsonDocument(recovery).toJson(QJsonDocument::Compact));
    file.commit();
}

void Backend::restoreRecovery() {
    QFile file(m_recoveryPath);
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument json = QJsonDocument::fromJson(file.readAll());
    if (!json.isObject() || !json.object().contains(QStringLiteral("text"))) {
        // Unreadable now means unreadable every launch; do not keep claiming it.
        file.remove();
        return;
    }
    const QJsonObject recovery = json.object();
    loadDocumentText(recovery.value(QStringLiteral("text")).toString());
    const QUrl recoveredUrl(recovery.value(QStringLiteral("fileUrl")).toString());
    QFile diskFile(recoveredUrl.toLocalFile());
    if (recoveredUrl.isLocalFile() && diskFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const QByteArray contents = diskFile.readAll();
        setKnownFileContents(contents, QString::fromUtf8(contents));
    } else {
        clearKnownFileContents();
    }
    setFileUrl(recoveredUrl);
    // The file may have moved on since this draft was written, and the draft
    // alone cannot tell. Leave overwriting it to an explicit save.
    m_autoSaveSuspended = recoveredUrl.isLocalFile();
    watchCurrentFile();
    setModified(true);
    setStatus(tr("Recovered unsaved changes"));
}

void Backend::clearRecovery() {
    m_recoveryTimer.stop();
    QFile::remove(m_recoveryPath);
}

void Backend::unwatchFiles() {
    m_fileCheckTimer.stop();
    const QStringList watched = m_fileWatcher.files() + m_fileWatcher.directories();
    if (!watched.isEmpty())
        m_fileWatcher.removePaths(watched);
}

// A missing file cannot be watched, so watch its folder instead to notice it
// coming back.
void Backend::watchCurrentFile() {
    unwatchFiles();
    if (!m_fileUrl.isLocalFile())
        return;
    const QFileInfo info(m_fileUrl.toLocalFile());
    m_fileMissing = !info.exists();
    if (info.exists())
        m_fileWatcher.addPath(info.filePath());
    else if (info.dir().exists())
        m_fileWatcher.addPath(info.dir().path());
}

void Backend::checkWatchedFile() {
    // Atomic saves replace the watched inode, which drops it from the
    // watcher, so re-arm it either way. Our own save is not an outside edit.
    const bool wasMissing = m_fileMissing;
    watchCurrentFile();
    if (diskMatchesKnownContents())
        return;
    // A file that was already missing has been reported, or was never there.
    // One that turns up again is an outside edit like any other, even while
    // the writer is still looking at the removal.
    if (m_fileMissing && wasMissing)
        return;
    reportExternalChange(m_fileMissing);
}

// Black or white, whichever reads on the color (WCAG relative luminance).
QString Backend::readableOn(const QString &color) {
    const QColor c(color);
    auto linear = [](double v) { return v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4); };
    const double luminance = .2126 * linear(c.redF()) + .7152 * linear(c.greenF()) + .0722 * linear(c.blueF());
    return luminance > .179 ? QStringLiteral("black") : QStringLiteral("white");
}

// A quoted TOML value ends at its closing quote; whatever trails it is an inline comment.
QString Backend::tomlValue(const QString &text) {
    const QString value = text.trimmed();
    if (value.isEmpty())
        return value;

    const QChar quote = value.front();
    if (quote != QLatin1Char('"') && quote != QLatin1Char('\''))
        return value;

    const int close = value.indexOf(quote, 1);
    return close < 0 ? value : value.mid(1, close - 1);
}

void Backend::loadOmarchyTheme() {
    const QString colorsPath = QDir::homePath()
        + QStringLiteral("/.local/state/omarchy/current/theme/colors.toml");
    QString themeMode;
    QString background;
    QString foreground;
    QString accent;
    QString selection;
    QString selectionBackground;
    QString selectionForeground;
    QString brightForeground;
    QString lighterBackground;
    QString magenta;
    QVariantMap palette;
    QFile file(colorsPath);
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&file);
        while (!in.atEnd()) {
            const QString line = in.readLine().trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
                continue;

            const int equals = line.indexOf(QLatin1Char('='));
            if (equals < 0)
                continue;

            const QString key = line.left(equals).trimmed();
            const QString value = tomlValue(line.mid(equals + 1));

            if (key == QStringLiteral("mode"))
                themeMode = value;
            else if (key == QStringLiteral("background"))
                background = value;
            else if (key == QStringLiteral("foreground"))
                foreground = value;
            else if (key == QStringLiteral("accent"))
                accent = value;
            else if (key == QStringLiteral("selection"))
                selection = value;
            else if (key == QStringLiteral("selection_background"))
                selectionBackground = value;
            else if (key == QStringLiteral("selection_foreground"))
                selectionForeground = value;
            else if (key == QStringLiteral("bright_foreground"))
                brightForeground = value;
            else if (key == QStringLiteral("lighter_background"))
                lighterBackground = value;
            else if (key == QStringLiteral("magenta"))
                magenta = value;
            if ((key == QStringLiteral("red") || key == QStringLiteral("green")
                    || key == QStringLiteral("yellow") || key == QStringLiteral("blue"))
                    && QColor(value).isValid())
                palette.insert(key, value);
        }
    }

    const bool wasDark = m_darkMode;
    const QStringList previousColors{m_themeBackground, m_themeForeground, m_themeAccent,
                                     m_themeSelection, m_themeSelectionForeground,
                                     m_themePanelBackground, m_themeMath};

    bool themeIsDark = m_systemDarkMode;
    if (themeMode == QStringLiteral("dark")) {
        themeIsDark = true;
    } else if (themeMode == QStringLiteral("light")) {
        themeIsDark = false;
    } else {
        const QColor parsedBackground(background);
        if (parsedBackground.isValid()) {
            const double luminance = 0.299 * parsedBackground.redF()
                + 0.587 * parsedBackground.greenF() + 0.114 * parsedBackground.blueF();
            themeIsDark = luminance < 0.5;
        }
    }
    m_darkMode = themeIsDark;

    // The defaults follow the mode the theme resolved to, so a colour we cannot
    // read costs that one colour rather than the contrast of the whole editor.
    m_themeBackground = m_darkMode ? QStringLiteral("#101010") : QStringLiteral("#ffffff");
    m_themeForeground = m_darkMode ? QStringLiteral("#eeeeee") : QStringLiteral("#222324");
    m_themeAccent = m_darkMode ? QStringLiteral("#5584aa") : QStringLiteral("#2077b2");
    m_themeSelection = m_darkMode ? QStringLiteral("#186a9a") : QStringLiteral("#2077b2");

    // An unparseable colour reaches QML as black, so keep the default instead.
    // Later calls win, so each fallback is applied before what it falls back from.
    const auto applyColor = [](QString &target, const QString &value) {
        if (QColor(value).isValid())
            target = value;
    };
    applyColor(m_themeBackground, background);
    applyColor(m_themeForeground, foreground);
    applyColor(m_themeAccent, accent);
    applyColor(m_themeSelection, selectionBackground);
    applyColor(m_themeSelection, selection);
    m_themeSelectionForeground = m_themeForeground;
    applyColor(m_themeSelectionForeground, brightForeground);
    applyColor(m_themeSelectionForeground, selectionForeground);
    // Math stands apart from prose in the theme's magenta, or its accent.
    m_themeMath = m_themeAccent;
    applyColor(m_themeMath, magenta);

    // Omarchy themes name a lighter background for panels like the one code
    // sits on, so use the shade the theme chose. Not every theme sets the key,
    // and a few set it to the page background, which would leave code with no
    // panel at all: mix a shade of the page towards the text for those. Mixing,
    // unlike lightening, still moves on a pure black background.
    const QColor page(m_themeBackground);
    const QColor lighter(lighterBackground);
    m_themePanelBackground = (lighter.isValid() && lighter != page
                                 ? lighter
                                 : blend(page, QColor(m_themeForeground), 0.06)).name();

    if (m_highlighter) {
        m_highlighter->setTheme(m_darkMode, m_themeBackground, m_themeForeground,
                                m_themeAccent, m_themePanelBackground, m_themeMath);
    }

    if (m_darkMode != wasDark)
        emit darkModeChanged();
    const QStringList colors{m_themeBackground, m_themeForeground, m_themeAccent,
                             m_themeSelection, m_themeSelectionForeground,
                             m_themePanelBackground, m_themeMath};
    const bool paletteChanged = palette != m_themePalette;
    m_themePalette = palette;
    if (colors != previousColors || paletteChanged)
        emit themeColorsChanged();
    writeTerminalScheme();
}

void Backend::watchOmarchyTheme() {
    const QStringList watched = m_themeWatcher.files() + m_themeWatcher.directories();
    if (!watched.isEmpty())
        m_themeWatcher.removePaths(watched);

    const QString currentDir = QDir::homePath()
        + QStringLiteral("/.local/state/omarchy/current");
    const QString themeDir = currentDir + QStringLiteral("/theme");
    const QString colorsPath = themeDir + QStringLiteral("/colors.toml");

    if (QDir(currentDir).exists())
        m_themeWatcher.addPath(currentDir);
    if (QDir(themeDir).exists())
        m_themeWatcher.addPath(themeDir);
    if (QFile::exists(colorsPath))
        m_themeWatcher.addPath(colorsPath);
}

QUrl Backend::suggestedSaveUrl() const {
    if (m_fileUrl.isLocalFile())
        return m_fileUrl;

    const QString savedDirectory = QSettings().value(lastSaveDirectorySetting).toString();
    const QDir directory = savedDirectory.isEmpty() || !QDir(savedDirectory).exists()
        ? QDir::home()
        : QDir(savedDirectory);
    return QUrl::fromLocalFile(
        directory.filePath(suggestedFileName(currentDocumentText())));
}

// toPlainText() turns non-breaking spaces into spaces and line separators
// into newlines, which saving would write over the file's own characters.
QString Backend::currentDocumentText() const {
    if (!m_document)
        return {};
    QString text = m_document->toRawText();
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    return text;
}

int Backend::countWords(const QString &text) {
    const QChar *data = text.constData();
    const qsizetype size = text.size();
    int count = 0;
    bool inWord = false;
    bool pendingJoiner = false;

    // Count unspaced Han and kana characters individually, acting as boundaries
    // between surrounding space-delimited words, in a single allocation-free pass.
    for (qsizetype i = 0; i < size;) {
        switch (classifyWordChar(decodeCodePoint(data, size, i))) {
        case WordCharKind::Word:
            if (!inWord)
                ++count;
            inWord = true;
            pendingJoiner = false;
            break;
        case WordCharKind::Joiner:
            if (inWord && !pendingJoiner) {
                pendingJoiner = true;
            } else {
                inWord = false;
                pendingJoiner = false;
            }
            break;
        case WordCharKind::Cjk:
            ++count;
            inWord = false;
            pendingJoiner = false;
            break;
        case WordCharKind::Other:
            inWord = false;
            pendingJoiner = false;
            break;
        }
    }
    return count;
}

QString Backend::suggestedFileName(const QString &text) {
    // A document's first line is most often \documentclass, so its title
    // names it, or failing that a first line of plain text.
    static const QRegularExpression title(QStringLiteral("\\\\title\\{([^}\\n]*)\\}"));
    const QRegularExpressionMatch titled = title.match(text);
    QString name = titled.hasMatch() ? titled.captured(1).trimmed()
                                     : text.section(QLatin1Char('\n'), 0, 0).trimmed();
    if (name.startsWith(QLatin1Char('\\')) || name.startsWith(QLatin1Char('%')))
        name.clear();
    name.replace(QRegularExpression(QStringLiteral("[/\\x00-\\x1f\\x7f]")),
                 QStringLiteral("-"));
    name = name.left(120).trimmed();
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral(".."))
        name = tr("Untitled");
    if (!name.endsWith(QStringLiteral(".tex"), Qt::CaseInsensitive))
        name += QStringLiteral(".tex");
    return name;
}

void Backend::setWordCount(int words) {
    if (m_wordCount == words)
        return;

    m_wordCount = words;
    emit wordCountChanged();
}

void Backend::refreshWordCount() {
    // One count at a time; edits made while it runs get one more after it.
    if (m_wordCountWatcher.isRunning()) {
        m_wordCountAgain = true;
        return;
    }
    // editorTextChanged keeps m_lastDocumentText current, and handing the
    // worker that shared copy saves reading the whole document out again.
    m_wordCountStale = false;
    m_wordCountWatcher.setFuture(QtConcurrent::run(&Backend::countWords, m_lastDocumentText));
}

void Backend::scheduleWordCount() {
    m_wordCountTimer.start();
}

void Backend::applyDocumentTypography() {
    if (!m_document)
        return;

    // A full pass is only used for a freshly attached document, so it is safe
    // to drop undo history here (re-enabling clears the stack anyway). A loaded
    // file gets the line height as it is inserted, in loadDocumentText.
    const bool undoEnabled = m_document->isUndoRedoEnabled();
    m_document->setUndoRedoEnabled(false);

    m_formattingTypography = true;
    QTextCursor cursor(m_document);
    cursor.select(QTextCursor::Document);
    cursor.mergeBlockFormat(lineHeightFormat());
    m_formattingTypography = false;

    m_document->setUndoRedoEnabled(undoEnabled);
}

void Backend::reapplyTypographyToChange() {
    if (!m_document)
        return;

    // Format only the block(s) touched by the last edit instead of the whole
    // document, and fold the change into the preceding edit command so a single
    // undo reverts both the text and its formatting.
    const int maxPos = m_document->characterCount() - 1;
    const int start = qBound(0, m_lastChangePos, maxPos);
    const int end = qBound(start, m_lastChangePos + m_lastChangeAdded, maxPos);

    // Blocks that already have it are left alone: an undo brings their format
    // back with the text, and merging anyway would push a command that clears
    // the redo stack.
    bool needed = false;
    for (QTextBlock block = m_document->findBlock(start);
         block.isValid() && block.position() <= end; block = block.next()) {
        const QTextBlockFormat format = block.blockFormat();
        if (format.lineHeightType() != QTextBlockFormat::ProportionalHeight
                || format.lineHeight() != typoraLineHeightPercent) {
            needed = true;
            break;
        }
    }
    if (!needed)
        return;

    m_formattingTypography = true;
    QTextCursor cursor(m_document);
    cursor.joinPreviousEditBlock();
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    cursor.mergeBlockFormat(lineHeightFormat());
    cursor.endEditBlock();
    m_formattingTypography = false;
}

// ---- The file tree, git, and the terminal ------------------------------

void Backend::updateTreeRoot() {
    const QString folder = m_fileUrl.isLocalFile()
        ? QFileInfo(m_fileUrl.toLocalFile()).absolutePath()
        : QString();
    QString repo;
    if (!folder.isEmpty()) {
        QProcess git;
        git.start(QStringLiteral("git"), {QStringLiteral("-C"), folder,
                                          QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel")});
        if (git.waitForFinished(2000) && git.exitStatus() == QProcess::NormalExit
                && git.exitCode() == 0)
            repo = QString::fromUtf8(git.readAllStandardOutput()).trimmed();
    }
    const QString root = repo.isEmpty() ? folder : repo;
    if (repo == m_repoRoot && root == m_treeRoot)
        return;

    m_repoRoot = repo;
    m_treeRoot = root;
    if (m_fileModel && !root.isEmpty())
        m_fileModel->setRootPath(root);
    m_gitState = GitStatus::State();
    m_gitFiles.clear();
    emit treeRootChanged();
    emit gitChanged();
    refreshGit();
}

void Backend::refreshGit() {
    if (m_repoRoot.isEmpty())
        return;
    // One status at a time; a request meanwhile runs once it is done.
    if (m_gitProcess) {
        m_gitAgain = true;
        return;
    }

    auto *git = new QProcess(this);
    m_gitProcess = git;
    // A status run in the background must never hold the index lock that a
    // commit typed in the terminal needs.
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("GIT_OPTIONAL_LOCKS"), QStringLiteral("0"));
    git->setProcessEnvironment(environment);
    const QString root = m_repoRoot;

    const auto done = [this, git]() {
        git->deleteLater();
        m_gitProcess = nullptr;
        if (m_gitAgain) {
            m_gitAgain = false;
            refreshGit();
        }
    };
    connect(git, &QProcess::finished, this,
            [this, git, root, done](int exitCode, QProcess::ExitStatus status) {
        if (status == QProcess::NormalExit && exitCode == 0 && root == m_repoRoot) {
            const GitStatus::State state = GitStatus::parse(git->readAllStandardOutput());
            if (!(state == m_gitState)) {
                m_gitState = state;
                QVariantMap files;
                const QHash<QString, QString> marked = GitStatus::withFolders(state.files);
                for (auto it = marked.cbegin(); it != marked.cend(); ++it)
                    files.insert(QDir(root).filePath(it.key()), it.value());
                m_gitFiles = files;
                emit gitChanged();
            }
        }
        done();
    });
    connect(git, &QProcess::errorOccurred, this, [done](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            done();
    });
    git->start(QStringLiteral("git"), {QStringLiteral("-C"), root, QStringLiteral("status"),
                                       QStringLiteral("--porcelain=v2"), QStringLiteral("--branch"),
                                       QStringLiteral("-z")});
}

QVariantMap Backend::gitSummary() const {
    return {{QStringLiteral("isRepo"), !m_repoRoot.isEmpty()},
            {QStringLiteral("branch"), m_gitState.branch},
            {QStringLiteral("upstream"), m_gitState.upstream},
            {QStringLiteral("ahead"), m_gitState.ahead},
            {QStringLiteral("behind"), m_gitState.behind},
            {QStringLiteral("staged"), m_gitState.staged},
            {QStringLiteral("unstaged"), m_gitState.unstaged},
            {QStringLiteral("untracked"), m_gitState.untracked},
            {QStringLiteral("conflicts"), m_gitState.conflicts}};
}

QObject *Backend::fileModel() {
    if (!m_fileModel) {
        m_fileModel = new QFileSystemModel(this);
        m_fileModel->setReadOnly(true);
        // Hidden files stay hidden, .git among them.
        m_fileModel->setFilter(QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot);
        if (!m_treeRoot.isEmpty())
            m_fileModel->setRootPath(m_treeRoot);
    }
    return m_fileModel;
}

qreal Backend::touchpadScrollFactor() const {
    bool ok = false;
    const qreal factor = QSettings().value(QStringLiteral("editor/touchpadScrollFactor"), 2.0).toDouble(&ok);
    return ok ? qBound<qreal>(0.25, factor, 8.0) : 2.0;
}

QString Backend::terminalDirectory() const {
    return m_fileUrl.isLocalFile() ? QFileInfo(m_fileUrl.toLocalFile()).absolutePath() : QString();
}

QString Backend::terminalFont() const {
    // The desktop's monospace family, which `omarchy font set` chooses.
    return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
}

bool Backend::opensHere(const QString &path) const {
    static const QStringList suffixes{QStringLiteral("tex"), QStringLiteral("bib"),
                                      QStringLiteral("sty"), QStringLiteral("cls"),
                                      QStringLiteral("bst"), QStringLiteral("ltx"),
                                      QStringLiteral("md"), QStringLiteral("txt")};
    return suffixes.contains(QFileInfo(path).suffix().toLower());
}

bool Backend::isDirectory(const QString &path) const {
    return QFileInfo(path).isDir();
}

QModelIndex Backend::fileIndex(const QString &path) {
    fileModel();
    return m_fileModel->index(path);
}

QString Backend::filePathAt(const QModelIndex &index) {
    fileModel();
    return m_fileModel->filePath(index);
}

QVariantList Backend::gitCommands() const {
    GitStatus::State state = m_gitState;
    state.isRepo = !m_repoRoot.isEmpty();
    QString file;
    QString code;
    if (m_fileUrl.isLocalFile()) {
        const QString path = QFileInfo(m_fileUrl.toLocalFile()).absoluteFilePath();
        // The terminal opens in the file's folder, so its bare name finds it.
        file = GitStatus::shellQuote(QFileInfo(path).fileName());
        code = m_gitFiles.value(path).toString();
    }
    return gitSuggestions(state, file, code);
}

QVariantList Backend::gitSuggestions(const GitStatus::State &state, const QString &fileArgument,
                                     const QString &fileCode) {
    QVariantList list;
    const auto add = [&list](const QString &command, const QString &description, int caretBack = 0) {
        list.append(QVariantMap{{QStringLiteral("command"), command},
                                {QStringLiteral("description"), description},
                                {QStringLiteral("caretBack"), caretBack}});
    };

    if (!state.isRepo) {
        add(QStringLiteral("git init"), tr("Start a repository in this folder"));
        return list;
    }

    if (state.conflicts > 0) {
        add(QStringLiteral("git diff --name-only --diff-filter=U"), tr("List the files in conflict"));
        add(QStringLiteral("git merge --abort"), tr("Give up the merge and go back"));
    }
    if (!fileArgument.isEmpty() && !fileCode.isEmpty()) {
        if (fileCode != QLatin1String("U"))
            add(QStringLiteral("git diff -- ") + fileArgument, tr("See what changed in this file"));
        add(QStringLiteral("git add -- ") + fileArgument, tr("Stage this file"));
    }
    if (state.unstaged + state.untracked > 0)
        add(QStringLiteral("git add -A"), tr("Stage every change"));
    if (state.staged > 0) {
        add(QStringLiteral("git commit -m \"\""), tr("Commit what is staged"), 1);
        add(QStringLiteral("git diff --staged"), tr("See what the next commit holds"));
    } else if (state.unstaged > 0) {
        add(QStringLiteral("git commit -am \"\""), tr("Commit every change to tracked files"), 1);
    }
    if (!state.branch.isEmpty() && state.upstream.isEmpty())
        add(QStringLiteral("git push -u origin ") + GitStatus::shellQuote(state.branch),
            tr("Publish this branch"));
    else if (state.ahead > 0)
        add(QStringLiteral("git push"), tr("Send %n commits upstream", "", state.ahead));
    if (state.behind > 0)
        add(QStringLiteral("git pull --rebase"), tr("Bring in %n commits from upstream", "", state.behind));
    add(QStringLiteral("git status"), tr("Show the state of the repository"));
    add(QStringLiteral("git log --oneline --graph -15"), tr("Show recent history"));
    if (!state.upstream.isEmpty())
        add(QStringLiteral("git fetch"), tr("Check upstream for new commits"));
    if (state.staged + state.unstaged > 0)
        add(QStringLiteral("git stash"), tr("Set the changes aside"));
    add(QStringLiteral("git switch -c "), tr("Start a new branch"));
    add(QStringLiteral("git switch -"), tr("Go back to the previous branch"));
    return list;
}

QString Backend::terminalColorScheme(const QString &footIni) {
    QHash<QString, QColor> colors;
    bool inColors = false;
    const QStringList lines = footIni.split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.startsWith(QLatin1Char('['))) {
            // [colors] in older foot, [colors-dark] or [colors-light] now.
            inColors = line.startsWith(QLatin1String("[colors"));
            continue;
        }
        const int equals = line.indexOf(QLatin1Char('='));
        if (!inColors || equals < 0 || line.startsWith(QLatin1Char('#')))
            continue;
        const QString key = line.left(equals).trimmed();
        const QColor color(QLatin1Char('#') + line.mid(equals + 1).trimmed());
        if (color.isValid() && !colors.contains(key))
            colors.insert(key, color);
    }
    if (!colors.contains(QStringLiteral("foreground")) || !colors.contains(QStringLiteral("background")))
        return {};

    // xterm's palette stands in for whatever the theme leaves out.
    static const char *const fallback[16] = {
        "#000000", "#cd0000", "#00cd00", "#cdcd00", "#0000ee", "#cd00cd", "#00cdcd", "#e5e5e5",
        "#7f7f7f", "#ff0000", "#00ff00", "#ffff00", "#5c5cff", "#ff00ff", "#00ffff", "#ffffff"};
    const auto entry = [](const QString &name, const QColor &color) {
        return QStringLiteral("[%1]\nBold=false\nColor=%2,%3,%4\nTransparency=false\n\n")
            .arg(name).arg(color.red()).arg(color.green()).arg(color.blue());
    };
    const QColor foreground = colors.value(QStringLiteral("foreground"));
    const QColor background = colors.value(QStringLiteral("background"));
    QString scheme = entry(QStringLiteral("Background"), background)
        + entry(QStringLiteral("BackgroundIntense"), background)
        + entry(QStringLiteral("Foreground"), foreground)
        + entry(QStringLiteral("ForegroundIntense"), colors.value(QStringLiteral("bright7"), foreground));
    for (int i = 0; i < 8; ++i) {
        scheme += entry(QStringLiteral("Color%1").arg(i),
                        colors.value(QStringLiteral("regular%1").arg(i), QColor(fallback[i])));
        scheme += entry(QStringLiteral("Color%1Intense").arg(i),
                        colors.value(QStringLiteral("bright%1").arg(i), QColor(fallback[i + 8])));
    }
    return scheme + QStringLiteral("[General]\nDescription=Omarchy\nOpacity=1\n");
}

QString Backend::terminalImportPath() {
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/qml");
}

void Backend::writeTerminalScheme() {
    QFile foot(QDir::homePath() + QStringLiteral("/.local/state/omarchy/current/theme/foot.ini"));
    QString scheme;
    if (foot.open(QIODevice::ReadOnly | QIODevice::Text))
        scheme = terminalColorScheme(QString::fromUtf8(foot.readAll()));
    // A theme without foot colours still gets its page and text colours.
    if (scheme.isEmpty()) {
        scheme = terminalColorScheme(QStringLiteral("[colors]\nforeground=%1\nbackground=%2\n")
                                         .arg(m_themeForeground.mid(1), m_themeBackground.mid(1)));
    }
    const QString folder = terminalImportPath() + QStringLiteral("/QMLTermWidget/color-schemes");
    QDir().mkpath(folder);
    QSaveFile file(folder + QStringLiteral("/Omarchy.colorscheme"));
    if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        file.write(scheme.toUtf8());
        file.commit();
    }
}

// Verbatim text, an environment or \verb, is literal: no snippets or
// automatic \end in it.
void Backend::updateIssueLines() {
    if (!m_highlighter)
        return;
    QHash<int, bool> lines;
    const QString path = m_fileUrl.isLocalFile() ? QDir::cleanPath(m_fileUrl.toLocalFile()) : QString();
    const QVariantList issues = m_build.issues();
    for (const QVariant &value : issues) {
        const QVariantMap issue = value.toMap();
        const int line = issue.value(QStringLiteral("line")).toInt();
        if (line <= 0 || issue.value(QStringLiteral("file")).toString() != path
                || issue.value(QStringLiteral("severity")) == QLatin1String("check"))
            continue;
        const bool error = issue.value(QStringLiteral("severity")) == QLatin1String("error");
        lines.insert(line, lines.value(line) || error);
    }
    m_highlighter->setIssueLines(lines);
}

bool Backend::insideVerbatim(int position) const {
    if (!m_document)
        return false;
    const int clamped = qBound(0, position, m_document->characterCount() - 1);
    const QTextBlock block = m_document->findBlock(clamped);
    if (!block.isValid())
        return false;
    int state = block.previous().isValid() ? block.previous().userState() : 0;
    const int offset = clamped - block.position();
    const QList<LatexHighlighter::Token> tokens = LatexHighlighter::tokens(block.text(), state);
    for (const LatexHighlighter::Token &token : tokens) {
        if (token.kind == LatexHighlighter::Kind::Verbatim
                && offset >= token.start && offset <= token.start + token.length)
            return true;
    }
    // A line that opens verbatim and stops short holds it from its end on.
    return LatexHighlighter::isVerbatim(state) && offset >= block.text().size();
}

QVariantMap Backend::completionContext(int position) const {
    if (!m_document || insideVerbatim(position))
        return {};
    const QTextBlock block = m_document->findBlock(qBound(0, position, m_document->characterCount() - 1));
    if (!block.isValid())
        return {};
    const LatexProject::Context context =
        LatexProject::contextAt(block.text().left(position - block.position()));
    if (context.kind.isEmpty())
        return {};
    return {{QStringLiteral("kind"), context.kind},
            {QStringLiteral("start"), block.position() + context.start},
            {QStringLiteral("query"), context.query}};
}

void Backend::refreshCompletions() {
    const QString path = m_fileUrl.isLocalFile() ? QDir::cleanPath(m_fileUrl.toLocalFile()) : QString();
    const QString main = m_build.mainFile();
    m_project.scan(!main.isEmpty() ? QFileInfo(main).absolutePath()
                   : !path.isEmpty() ? QFileInfo(path).absolutePath() : QString());
    m_project.setLiveText(path, m_document ? m_document->toPlainText() : QString());
}

QVariantList Backend::completions(const QString &kind, const QString &query) const {
    return LatexProject::filter(m_project.entries(kind), query);
}

bool Backend::insideMath(int position) const {
    if (!m_document)
        return false;
    const int clamped = qBound(0, position, m_document->characterCount() - 1);
    const QTextBlock block = m_document->findBlock(clamped);
    if (!block.isValid())
        return false;
    // The tokenizer leaves in state where the text before the caret ends.
    int state = block.previous().isValid() ? qMax(0, block.previous().userState()) : 0;
    LatexHighlighter::tokens(block.text().left(clamped - block.position()), state);
    return state > 0 && !LatexHighlighter::isVerbatim(state);
}

QVariantMap Backend::latexTips(int position) const {
    QString before;
    if (m_document) {
        QTextCursor cursor(m_document);
        cursor.setPosition(qBound(0, position, m_document->characterCount() - 1), QTextCursor::KeepAnchor);
        before = cursor.selectedText();
        before.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    }
    // An empty document starts from a template: the /doc and /slides
    // snippets, as the writer may have changed them.
    if (m_document && m_document->toPlainText().trimmed().isEmpty()) {
        QVariantList templates;
        const QVariantList all = snippets();
        for (const QString trigger : {QStringLiteral("doc"), QStringLiteral("slides")}) {
            for (const QVariant &value : all) {
                const QVariantMap snippet = value.toMap();
                if (snippet.value(QStringLiteral("trigger")).toString() != trigger)
                    continue;
                templates.append(QVariantMap{
                    {QStringLiteral("command"), QStringLiteral("/") + trigger},
                    {QStringLiteral("description"), trigger == QLatin1String("doc")
                         ? tr("A minimal article that compiles as it is")
                         : tr("Minimal slides (beamer) with a title page")},
                    {QStringLiteral("body"), snippet.value(QStringLiteral("body"))}});
                break;
            }
        }
        return {{QStringLiteral("place"), QStringLiteral("start")},
                {QStringLiteral("title"), tr("A new document")},
                {QStringLiteral("tips"), templates}};
    }
    const QString place = LatexProject::placeAt(before, insideMath(position));
    QString title;
    if (place == QLatin1String("preamble"))
        title = tr("In the preamble");
    else if (place == QLatin1String("math"))
        title = tr("In a formula");
    else if (place == QLatin1String("list"))
        title = tr("In a list");
    else if (place == QLatin1String("table"))
        title = tr("In a table");
    else if (place == QLatin1String("figure"))
        title = tr("In a figure");
    else
        title = tr("In the text");
    return {{QStringLiteral("place"), place},
            {QStringLiteral("title"), title},
            {QStringLiteral("tips"), tipsFor(place)}};
}

QVariantList Backend::tipsFor(const QString &place) {
    QVariantList list;
    const auto add = [&list](const QString &command, const QString &description, const QString &body) {
        list.append(QVariantMap{{QStringLiteral("command"), command},
                                {QStringLiteral("description"), description},
                                {QStringLiteral("body"), body}});
    };
    if (place == QLatin1String("math")) {
        add(QStringLiteral("\\frac{a}{b}"), tr("A fraction; dfrac keeps it full size in the line"),
            QStringLiteral("\\frac{{{cursor}}}{}"));
        add(QStringLiteral("x^{2}  x_{i}"), tr("Braces hold more than one character up or down"),
            QStringLiteral("^{{{cursor}}}"));
        add(QStringLiteral("\\left( \\right)"), tr("Brackets that grow with what they hold"),
            QStringLiteral("\\left( {{cursor}} \\right)"));
        add(QStringLiteral("\\sqrt[n]{x}"), tr("A root, the index optional"),
            QStringLiteral("\\sqrt{{{cursor}}}"));
        add(QStringLiteral("\\sum_{i=1}^{n}"), tr("A sum with its limits; prod for a product"),
            QStringLiteral("\\sum_{i=1}^{{{cursor}}}"));
        add(QStringLiteral("\\int_{a}^{b} f(x)\\,dx"), tr("An integral; the thin space sets dx apart"),
            QStringLiteral("\\int_{{{cursor}}}^{} \\,dx"));
        add(QStringLiteral("\\mathbb{R}  \\mathcal{F}"), tr("Number sets and script letters (amssymb)"),
            QStringLiteral("\\mathbb{{{cursor}}}"));
        add(QStringLiteral("\\text{ if }"), tr("Words inside a formula, upright and spaced"),
            QStringLiteral("\\text{{{cursor}}}"));
        add(QStringLiteral("\\leq \\neq \\approx \\to \\cdot"), tr("Signs that have no key of their own"),
            QStringLiteral("\\leq {{cursor}}"));
        add(QStringLiteral("\\sin \\log \\operatorname{rank}"), tr("Function names stay upright"),
            QStringLiteral("\\operatorname{{{cursor}}}"));
        add(QStringLiteral("\\vec{v}  \\hat{x}  \\bar{x}"), tr("Accents over a letter"),
            QStringLiteral("\\vec{{{cursor}}}"));
        add(QStringLiteral("\\begin{pmatrix} a & b \\\\ c & d \\end{pmatrix}"),
            tr("A matrix: & between columns, a double backslash between rows"),
            QStringLiteral("\\begin{pmatrix}\n  {{cursor}}\n\\end{pmatrix}"));
        add(QStringLiteral("&=  \\\\  \\notag"), tr("In align: & lines up, a double backslash breaks, notag drops a number"),
            QStringLiteral("&= {{cursor}}"));
        return list;
    }
    if (place == QLatin1String("list")) {
        add(QStringLiteral("\\item"), tr("Starts the next item; Enter writes it for you"),
            QStringLiteral("\\item {{cursor}}"));
        add(QStringLiteral("\\item[label]"), tr("An item with its own label, or a term in a description"),
            QStringLiteral("\\item[{{cursor}}] "));
        add(QStringLiteral("\\begin{itemize} … \\end{itemize}"), tr("A list inside an item nests one level down"),
            QStringLiteral("\\begin{itemize}\n  \\item {{cursor}}\n\\end{itemize}"));
        add(QStringLiteral("\\begin{enumerate}[label=(\\alph*)]"), tr("Letters or other numbering (enumitem)"),
            QStringLiteral("\\begin{enumerate}[label=(\\alph*)]\n  \\item {{cursor}}\n\\end{enumerate}"));
        add(QStringLiteral("\\setlength{\\itemsep}{0pt}"), tr("Tighter items, written after the begin"),
            QStringLiteral("\\setlength{\\itemsep}{{{cursor}}0pt}"));
        return list;
    }
    if (place == QLatin1String("table")) {
        add(QStringLiteral("a & b \\\\"), tr("& between columns, a double backslash ends the row"),
            QStringLiteral("{{cursor}} &  \\\\"));
        add(QStringLiteral("\\toprule \\midrule \\bottomrule"), tr("Clean rules (booktabs) instead of hline"),
            QStringLiteral("\\midrule{{cursor}}"));
        add(QStringLiteral("\\multicolumn{2}{c}{…}"), tr("A cell across several columns"),
            QStringLiteral("\\multicolumn{2}{c}{{{cursor}}}"));
        add(QStringLiteral("{l c r p{3cm}}"), tr("Columns: left, centre, right, or a paragraph of a width"),
            QStringLiteral("p{{{cursor}}3cm}"));
        add(QStringLiteral("\\caption{…} \\label{tab:…}"), tr("The caption first, then the label that refers to it"),
            QStringLiteral("\\caption{{{cursor}}}\n\\label{tab:}"));
        add(QStringLiteral("\\centering"), tr("Centres the table inside its float"),
            QStringLiteral("\\centering{{cursor}}"));
        return list;
    }
    if (place == QLatin1String("figure")) {
        add(QStringLiteral("\\includegraphics[width=\\linewidth]{…}"), tr("A picture as wide as the text (graphicx)"),
            QStringLiteral("\\includegraphics[width=\\linewidth]{{{cursor}}}"));
        add(QStringLiteral("\\caption{…} \\label{fig:…}"), tr("The caption first, then the label that refers to it"),
            QStringLiteral("\\caption{{{cursor}}}\n\\label{fig:}"));
        add(QStringLiteral("\\centering"), tr("Centres the picture inside its float"),
            QStringLiteral("\\centering{{cursor}}"));
        add(QStringLiteral("\\begin{figure}[htbp]"), tr("Where the float may go: here, top, bottom, own page"),
            QStringLiteral("[htbp]{{cursor}}"));
        add(QStringLiteral("\\begin{subfigure}{0.48\\linewidth}"), tr("Pictures side by side (subcaption)"),
            QStringLiteral("\\begin{subfigure}{0.48\\linewidth}\n  {{cursor}}\n\\end{subfigure}"));
        return list;
    }
    if (place == QLatin1String("preamble")) {
        add(QStringLiteral("\\usepackage{amsmath, amssymb}"), tr("Math environments and symbols"),
            QStringLiteral("\\usepackage{amsmath, amssymb}{{cursor}}"));
        add(QStringLiteral("\\usepackage[italian]{babel}"), tr("Hyphenation and names in the document's language"),
            QStringLiteral("\\usepackage[{{cursor}}italian]{babel}"));
        add(QStringLiteral("\\usepackage[margin=2.5cm]{geometry}"), tr("Page margins"),
            QStringLiteral("\\usepackage[margin={{cursor}}2.5cm]{geometry}"));
        add(QStringLiteral("\\usepackage{graphicx}"), tr("Pictures with includegraphics"),
            QStringLiteral("\\usepackage{graphicx}{{cursor}}"));
        add(QStringLiteral("\\usepackage{booktabs}"), tr("Clean table rules"),
            QStringLiteral("\\usepackage{booktabs}{{cursor}}"));
        add(QStringLiteral("\\usepackage{hyperref}"), tr("Clickable references and links; load it last"),
            QStringLiteral("\\usepackage{hyperref}{{cursor}}"));
        add(QStringLiteral("\\usepackage[backend=biber]{biblatex}"), tr("A bibliography from a .bib file"),
            QStringLiteral("\\usepackage[backend=biber]{biblatex}\n\\addbibresource{{{cursor}}refs.bib}"));
        add(QStringLiteral("\\newcommand{\\R}{\\mathbb{R}}"), tr("A command of your own for what you write often"),
            QStringLiteral("\\newcommand{\\{{cursor}}}{}"));
        add(QStringLiteral("\\title{…} \\author{…} \\date{…}"), tr("What maketitle prints"),
            QStringLiteral("\\title{{{cursor}}}\n\\author{}\n\\date{\\today}"));
        return list;
    }
    add(QStringLiteral("$…$   \\[ … \\]"), tr("A formula in the line, or on its own"),
        QStringLiteral("${{cursor}}$"));
    add(QStringLiteral("\\emph{…}"), tr("Emphasis, Ctrl+I; textbf for bold, Ctrl+B"),
        QStringLiteral("\\emph{{{cursor}}}"));
    add(QStringLiteral("\\label{…}  \\ref{…}"), tr("Name a place, then refer to it; the number follows"),
        QStringLiteral("\\label{{{cursor}}}"));
    add(QStringLiteral("Figure~\\ref{…}"), tr("A tie keeps the word and its number on one line"),
        QStringLiteral("~\\ref{{{cursor}}}"));
    add(QStringLiteral("\\cite{…}"), tr("Cite an entry of the bibliography"),
        QStringLiteral("\\cite{{{cursor}}}"));
    add(QStringLiteral("\\footnote{…}"), tr("A note at the foot of the page"),
        QStringLiteral("\\footnote{{{cursor}}}"));
    add(QStringLiteral("``quotes''"), tr("Quotation marks that open and close"),
        QStringLiteral("``{{cursor}}''"));
    add(QStringLiteral("1--10   a---b"), tr("An en dash for ranges, an em dash for a break"),
        QStringLiteral("--{{cursor}}"));
    add(QStringLiteral("\\section{…}"), tr("A new section; subsection one level down"),
        QStringLiteral("\\section{{{cursor}}}"));
    add(QStringLiteral("\\begin{figure} … \\end{figure}"), tr("A picture with a caption that floats"),
        QStringLiteral("\\begin{figure}[htbp]\n  \\centering\n  \\includegraphics[width=\\linewidth]{{{cursor}}}\n  \\caption{}\\label{fig:}\n\\end{figure}"));
    return list;
}

QVariantList Backend::outline() const {
    const QString current = m_fileUrl.isLocalFile() ? QDir::cleanPath(m_fileUrl.toLocalFile()) : QString();
    const QString main = m_build.mainFile().isEmpty() ? current : m_build.mainFile();
    struct Heading {
        int level;
        QString title;
        QString file;
        int line;
    };
    QList<Heading> headings;
    QSet<QString> visited;
    const QDir root = QFileInfo(main).absoluteDir();
    // The file in the editor as it is now; the others as saved.
    const auto textOf = [&](const QString &path) {
        if ((path == current || path.isEmpty()) && m_document)
            return m_document->toPlainText();
        QFile file(path);
        if (file.open(QIODevice::ReadOnly) && file.size() < (4 << 20))
            return QString::fromUtf8(file.readAll());
        return QString();
    };
    std::function<void(const QString &, int)> walk = [&](const QString &path, int depth) {
        if (depth > 8 || visited.contains(path))
            return;
        visited.insert(path);
        const QList<LatexProject::OutlineItem> items = LatexProject::outlineItems(textOf(path));
        for (const LatexProject::OutlineItem &item : items) {
            if (item.level >= 0) {
                headings.append({item.level, item.title, path, item.line});
                continue;
            }
            // TeX finds \input files from the main file's folder.
            QString included = QDir::cleanPath(root.absoluteFilePath(item.title));
            if (!QFileInfo(included).isFile() && QFileInfo(included + QStringLiteral(".tex")).isFile())
                included += QStringLiteral(".tex");
            if (QFileInfo(included).isFile())
                walk(included, depth + 1);
        }
    };
    walk(main, 0);

    int top = 6;
    for (const Heading &heading : std::as_const(headings))
        top = qMin(top, heading.level);
    QVariantList list;
    for (const Heading &heading : std::as_const(headings)) {
        list.append(QVariantMap{{QStringLiteral("level"), heading.level - top},
                                {QStringLiteral("title"), heading.title},
                                {QStringLiteral("file"), heading.file},
                                {QStringLiteral("line"), heading.line}});
    }
    return list;
}

int Backend::lineAt(int position) const {
    if (!m_document)
        return 1;
    const QTextBlock block = m_document->findBlock(qBound(0, position, m_document->characterCount() - 1));
    return block.isValid() ? block.blockNumber() + 1 : 1;
}

namespace {
// What pdfLaTeX, XeLaTeX and LuaLaTeX all read as they are.
bool usableAsIs(const QString &suffix) {
    static const QStringList suffixes{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                      QStringLiteral("pdf")};
    return suffixes.contains(suffix.toLower());
}

// "Screenshot 2026.png" → figures/screenshot-2026.png, then -2, -3 if taken.
QString freeImagePath(const QDir &folder, const QString &name, const QString &suffix) {
    QString base = name.toLower();
    static const QRegularExpression unsafe(QStringLiteral("[^a-z0-9]+"));
    base.replace(unsafe, QStringLiteral("-"));
    while (base.startsWith(QLatin1Char('-')))
        base.remove(0, 1);
    while (base.endsWith(QLatin1Char('-')))
        base.chop(1);
    if (base.isEmpty())
        base = QStringLiteral("image");
    QString path = folder.filePath(base + QLatin1Char('.') + suffix);
    for (int n = 2; QFileInfo::exists(path); ++n)
        path = folder.filePath(base + QLatin1Char('-') + QString::number(n) + QLatin1Char('.') + suffix);
    return path;
}
} // namespace

QString Backend::figureBody(const QStringList &paths, bool inFigure, bool lineBefore, bool lineAfter) {
    QStringList parts;
    bool caret = false;
    for (const QString &path : paths) {
        const QString graphic = QStringLiteral("\\includegraphics[width=0.8\\linewidth]{%1}").arg(path);
        if (inFigure) {
            parts << graphic;
            continue;
        }
        QString label = QFileInfo(path).completeBaseName();
        parts << QStringLiteral("\\begin{figure}[htbp]\n  \\centering\n  %1\n  \\caption{%2}\\label{fig:%3}\n\\end{figure}")
                     .arg(graphic, caret ? QString() : QStringLiteral("{{cursor}}"), label);
        caret = true;
    }
    return (lineBefore ? QStringLiteral("\n") : QString()) + parts.join(QLatin1Char('\n'))
         + (lineAfter ? QStringLiteral("\n") : QString());
}

QVariantMap Backend::pasteImage(int position) {
    const QClipboard *clipboard = QGuiApplication::clipboard();
    const QMimeData *mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime)
        return {};
    // Files copied in a file manager come as their addresses.
    if (mime->hasUrls()) {
        QVariantList images;
        for (const QUrl &url : mime->urls()) {
            const QFileInfo file(url.toLocalFile());
            if (!url.isLocalFile() || !file.isFile())
                return {};
            if (!usableAsIs(file.suffix()) && QImageReader::imageFormat(file.filePath()).isEmpty())
                return {};
            images << url;
        }
        if (!images.isEmpty())
            return importImages(images, position);
    }
    // Office suites and browsers add a picture of copied text: the text wins.
    if ((mime->hasText() && !mime->text().trimmed().isEmpty()) || !mime->hasImage())
        return {};
    const QImage image = qvariant_cast<QImage>(mime->imageData());
    if (image.isNull())
        return {};
    const QString main = m_build.mainFile();
    if (main.isEmpty())
        return {{QStringLiteral("error"), tr("Save the document first, to know where its images go")}};
    const QDir figures(QFileInfo(main).absolutePath() + QStringLiteral("/figures"));
    figures.mkpath(QStringLiteral("."));
    const QString path = freeImagePath(
        figures, QStringLiteral("pasted-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")),
        QStringLiteral("png"));
    if (!image.save(path, "PNG"))
        return {{QStringLiteral("error"), tr("Could not save the image in %1").arg(figures.path())}};
    QVariantMap result = importImages({QUrl::fromLocalFile(path)}, position);
    return result;
}

QVariantMap Backend::importImages(const QVariantList &urls, int position) {
    const QString main = m_build.mainFile();
    if (main.isEmpty())
        return {{QStringLiteral("error"), tr("Save the document first, to know where its images go")}};
    const QDir root = QFileInfo(main).absoluteDir();
    const QDir figures(root.filePath(QStringLiteral("figures")));
    QStringList placed;
    for (const QVariant &value : urls) {
        const QFileInfo source(value.toUrl().toLocalFile());
        if (!source.isFile())
            continue;
        const QString relative = root.relativeFilePath(source.absoluteFilePath());
        const bool inProject = !relative.startsWith(QLatin1String(".."));
        if (usableAsIs(source.suffix())) {
            // One already in the project is used where it is.
            if (inProject) {
                placed << relative;
                continue;
            }
            figures.mkpath(QStringLiteral("."));
            const QString target = freeImagePath(figures, source.completeBaseName(), source.suffix().toLower());
            if (QFile::copy(source.absoluteFilePath(), target))
                placed << root.relativeFilePath(target);
            continue;
        }
        // GIF, WebP, BMP…: TeX reads none of them, so they become PNG.
        QImageReader reader(source.absoluteFilePath());
        reader.setAutoTransform(true);
        const QImage image = reader.read();
        if (image.isNull())
            continue;
        figures.mkpath(QStringLiteral("."));
        const QString target = freeImagePath(figures, source.completeBaseName(), QStringLiteral("png"));
        if (image.save(target, "PNG"))
            placed << root.relativeFilePath(target);
    }
    if (placed.isEmpty())
        return {{QStringLiteral("error"), tr("LaTeX cannot use these files as images")}};

    QString before;
    QString after;
    if (m_document) {
        const QTextBlock block = m_document->findBlock(qBound(0, position, m_document->characterCount() - 1));
        before = block.text().left(position - block.position());
        after = block.text().mid(position - block.position());
    }
    QString textBefore;
    if (m_document) {
        QTextCursor cursor(m_document);
        cursor.setPosition(qBound(0, position, m_document->characterCount() - 1), QTextCursor::KeepAnchor);
        textBefore = cursor.selectedText();
        textBefore.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    }
    const bool inFigure = LatexProject::placeAt(textBefore, insideMath(position)) == QLatin1String("figure");
    const QString body = figureBody(placed, inFigure, !before.trimmed().isEmpty(), !after.trimmed().isEmpty());

    // \includegraphics needs graphicx, which beamer loads itself.
    QString mainText;
    const QString current = m_fileUrl.isLocalFile() ? QDir::cleanPath(m_fileUrl.toLocalFile()) : QString();
    if (main == current && m_document) {
        mainText = m_document->toPlainText();
    } else {
        QFile file(main);
        if (file.open(QIODevice::ReadOnly))
            mainText = QString::fromUtf8(file.read(1 << 20));
    }
    static const QRegularExpression graphicx(
        QStringLiteral("\\\\usepackage(?:\\[[^\\]]*\\])?\\{[^}]*\\b(?:graphicx|graphbox)\\b|\\\\documentclass(?:\\[[^\\]]*\\])?\\{beamer\\}"));
    QString status = placed.size() == 1 ? tr("Added %1").arg(placed.first()) : tr("Added %n images", "", int(placed.size()));
    if (!graphicx.match(mainText).hasMatch())
        status = tr("%1; load the graphicx package in the preamble").arg(status);
    return {{QStringLiteral("body"), body},
            {QStringLiteral("paths"), placed},
            {QStringLiteral("status"), status}};
}

QVariantList Backend::foldRanges() const {
    QVariantList list;
    if (!m_document)
        return list;
    for (const LatexProject::FoldRange &range : LatexProject::foldRanges(m_document->toPlainText())) {
        const QTextBlock line = m_document->findBlockByNumber(range.start - 1);
        const QTextBlock first = line.next();
        list.append(QVariantMap{{QStringLiteral("start"), range.start},
                                {QStringLiteral("end"), range.end},
                                {QStringLiteral("kind"), range.kind},
                                {QStringLiteral("folded"), first.isValid() && !first.isVisible()},
                                // Under an outer fold, nothing of it shows.
                                {QStringLiteral("hidden"), !line.isVisible()},
                                {QStringLiteral("position"), line.position()},
                                {QStringLiteral("lineEnd"), line.position() + line.length() - 1}});
    }
    return list;
}

void Backend::setLinesVisible(int first, int last, bool visible) {
    if (!m_document || last < first)
        return;
    const QTextBlock from = m_document->findBlockByNumber(first - 1);
    QTextBlock block = from;
    QTextBlock to = from;
    for (int line = first; block.isValid() && line <= last; ++line, block = block.next()) {
        block.setVisible(visible);
        to = block;
    }
    if (!from.isValid())
        return;
    // The layout takes the change from here; the editor redraws on
    // foldsChanged, as it keeps its own copy of what it drew.
    m_document->markContentsDirty(from.position(), to.position() + to.length() - from.position());
    redrawFolds();
}

void Backend::redrawFolds() {
    if (m_editorItem) {
        const QVariant margin = m_editorItem->property("textMargin");
        m_redrawingFolds = true;
        m_editorItem->setProperty("textMargin", margin.toReal() + 0.01);
        m_editorItem->setProperty("textMargin", margin);
        m_redrawingFolds = false;
    }
    emit foldsChanged();
}

bool Backend::showHiddenRun(const QTextBlock &inside) {
    if (!m_document || !inside.isValid() || inside.isVisible())
        return false;
    QTextBlock first = inside;
    while (first.previous().isValid() && !first.previous().isVisible())
        first = first.previous();
    QTextBlock last = inside;
    while (last.next().isValid() && !last.next().isVisible())
        last = last.next();
    for (QTextBlock block = first; block.isValid(); block = block.next()) {
        block.setVisible(true);
        if (block == last)
            break;
    }
    m_document->markContentsDirty(first.position(), last.position() + last.length() - first.position());
    return true;
}

bool Backend::toggleFold(int line) {
    for (const QVariant &value : foldRanges()) {
        const QVariantMap range = value.toMap();
        if (range.value(QStringLiteral("start")).toInt() != line)
            continue;
        const bool folded = range.value(QStringLiteral("folded")).toBool();
        setLinesVisible(line + 1, range.value(QStringLiteral("end")).toInt(), folded);
        return true;
    }
    return false;
}

int Backend::foldAt(int position) {
    if (!m_document)
        return -1;
    const int line = m_document->findBlock(qBound(0, position, m_document->characterCount() - 1)).blockNumber() + 1;
    // The innermost open range around the line, its own line included.
    QVariantMap best;
    for (const QVariant &value : foldRanges()) {
        const QVariantMap range = value.toMap();
        const int start = range.value(QStringLiteral("start")).toInt();
        const int end = range.value(QStringLiteral("end")).toInt();
        if (start <= line && line <= end && !range.value(QStringLiteral("folded")).toBool()
                && (best.isEmpty() || start >= best.value(QStringLiteral("start")).toInt()))
            best = range;
    }
    if (best.isEmpty())
        return -1;
    const int start = best.value(QStringLiteral("start")).toInt();
    setLinesVisible(start + 1, best.value(QStringLiteral("end")).toInt(), false);
    const QTextBlock kept = m_document->findBlockByNumber(start - 1);
    return kept.position() + kept.length() - 1;
}

bool Backend::unfoldAt(int position) {
    if (!m_document)
        return false;
    const QTextBlock block = m_document->findBlock(qBound(0, position, m_document->characterCount() - 1));
    const bool shown = showHiddenRun(block.isVisible() ? block.next() : block);
    if (shown)
        redrawFolds();
    return shown;
}

void Backend::unfoldAll() {
    if (!m_document)
        return;
    bool shown = false;
    for (QTextBlock block = m_document->begin(); block.isValid(); block = block.next()) {
        if (!block.isVisible()) {
            block.setVisible(true);
            shown = true;
        }
    }
    if (shown) {
        m_document->markContentsDirty(0, m_document->characterCount());
        redrawFolds();
    }
}

int Backend::stepOverFold(int from, int to) const {
    if (!m_document)
        return -1;
    const QTextBlock target = m_document->findBlock(qBound(0, to, m_document->characterCount() - 1));
    if (!target.isValid() || target.isVisible())
        return -1;
    QTextBlock before = target;
    while (before.isValid() && !before.isVisible())
        before = before.previous();
    QTextBlock after = target;
    while (after.isValid() && !after.isVisible())
        after = after.next();
    const QTextBlock origin = m_document->findBlock(qBound(0, from, m_document->characterCount() - 1));
    // A step of one character in from the line above goes on below, and
    // back; Up and Down never land here, as Qt moves them over hidden
    // lines itself. Longer moves are jumps, and open the fold.
    if (origin == before && to == from + 1 && after.isValid())
        return after.position();
    if (origin == after && to == from - 1 && before.isValid())
        return before.position() + before.length() - 1;
    return -2;
}
