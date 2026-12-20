#include <QtTest>
#include <QScopeGuard>
#include <QThreadPool>
#include <QSignalSpy>
#include <QSemaphore>
#include <QFont>
#include <QAbstractTextDocumentLayout>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QQuickStyle>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QStandardPaths>
#include <QClipboard>
#include <QMimeData>
#include <QPainter>
#include <QPdfWriter>
#include <private/qguiapplication_p.h>
#include <qpa/qplatformtheme.h>
#include "cli.h"

#include "backend.h"
#include "latexbuild.h"
#include "latexhighlighter.h"
#include "latexproject.h"
#include "gitstatus.h"
#include "portalfilepicker.h"
#include "translator.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

class FakePortalRequest : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Request")

public:
    bool closed = false;

public slots:
    void Close() { closed = true; }
};

class FakePortalChooser : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.FileChooser")

public:
    FakePortalChooser(QDBusConnection bus, QString clientService, FakePortalRequest *request)
        : m_bus(std::move(bus)), m_clientService(std::move(clientService)), m_request(request) {}

    QString lastMethod;
    QString lastTitle;
    QVariantMap lastOptions;
    QString lastRequestPath;

    void respond(uint code, const QVariantMap &results = {}) {
        QDBusMessage signal = QDBusMessage::createSignal(
            lastRequestPath, QStringLiteral("org.freedesktop.portal.Request"),
            QStringLiteral("Response"));
        signal << code << results;
        m_bus.send(signal);
    }

public slots:
    QDBusObjectPath OpenFile(const QString &, const QString &title, const QVariantMap &options) {
        return handleCall(QStringLiteral("OpenFile"), title, options);
    }

    QDBusObjectPath SaveFile(const QString &, const QString &title, const QVariantMap &options) {
        return handleCall(QStringLiteral("SaveFile"), title, options);
    }

private:
    QDBusObjectPath handleCall(const QString &method, const QString &title,
                               const QVariantMap &options) {
        lastMethod = method;
        lastTitle = title;
        lastOptions = options;
        if (!lastRequestPath.isEmpty())
            m_bus.unregisterObject(lastRequestPath);
        QString sender = m_clientService.mid(1);
        sender.replace(QLatin1Char('.'), QLatin1Char('_'));
        lastRequestPath = QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2")
                              .arg(sender, options.value(QStringLiteral("handle_token")).toString());
        m_bus.registerObject(lastRequestPath, m_request, QDBusConnection::ExportAllSlots);
        return QDBusObjectPath(lastRequestPath);
    }

    QDBusConnection m_bus;
    QString m_clientService;
    FakePortalRequest *m_request;
};

// Wraps the active platform theme and swaps the keys for the next and
// previous character, as a theme like KDE Plasma's or qt6ct may change them.
class SwappedCharacterKeysTheme : public QPlatformTheme {
public:
    explicit SwappedCharacterKeysTheme(QPlatformTheme *base) : m_base(base) {}

    QList<QKeySequence> keyBindings(QKeySequence::StandardKey key) const override {
        if (key == QKeySequence::MoveToNextChar)
            return m_base->keyBindings(QKeySequence::MoveToPreviousChar);
        if (key == QKeySequence::MoveToPreviousChar)
            return m_base->keyBindings(QKeySequence::MoveToNextChar);
        return m_base->keyBindings(key);
    }
    const QPalette *palette(Palette type) const override { return m_base->palette(type); }
    const QFont *font(Font type) const override { return m_base->font(type); }
    QVariant themeHint(ThemeHint hint) const override { return m_base->themeHint(hint); }
    Qt::ColorScheme colorScheme() const override { return m_base->colorScheme(); }

private:
    QPlatformTheme *m_base;
};

// Counts QML "Binding loop detected" warnings while it is alive, forwarding
// everything to the previous handler so test output stays intact.
class BindingLoopCounter {
public:
    BindingLoopCounter() {
        s_count = 0;
        m_previous = qInstallMessageHandler(handle);
        s_previous = m_previous;
    }
    ~BindingLoopCounter() { qInstallMessageHandler(m_previous); }
    int count() const { return s_count; }

private:
    static void handle(QtMsgType type, const QMessageLogContext &context, const QString &message) {
        if (message.contains(QLatin1String("Binding loop detected")))
            ++s_count;
        if (s_previous)
            s_previous(type, context, message);
    }
    static inline int s_count = 0;
    static inline QtMessageHandler s_previous = nullptr;
    QtMessageHandler m_previous = nullptr;
};

// Omatex's sources, beside the tests.
static QString sourceFolder() {
    return QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
}

// A source file with its comments left out (their examples aren't calls)
// and its strings kept whole, so neither hides the other.
static QString withoutComments(const QString &text, bool cpp) {
    QString out;
    for (qsizetype i = 0; i < text.size();) {
        const QChar c = text.at(i);
        if (text.mid(i, 2) == QLatin1String("//")) {
            const qsizetype end = text.indexOf(QLatin1Char('\n'), i);
            i = end < 0 ? text.size() : end;
        } else if (text.mid(i, 2) == QLatin1String("/*")) {
            const qsizetype end = text.indexOf(QLatin1String("*/"), i + 2);
            i = end < 0 ? text.size() : end + 2;
        } else if (cpp && c == QLatin1Char('"') && i > 0 && text.at(i - 1) == QLatin1Char('R')) {
            // A raw string (a pattern) is no translation; it is left out whole.
            const qsizetype open = text.indexOf(QLatin1Char('('), i);
            const QString close = QLatin1Char(')') + text.mid(i + 1, open - i - 1) + QLatin1Char('"');
            out += QLatin1String("\"\"");
            i = text.indexOf(close, open) + close.size();
        } else if (c == QLatin1Char('"') || c == QLatin1Char('\'') || c == QLatin1Char('`')) {
            qsizetype end = i + 1;
            while (end < text.size() && text.at(end) != c)
                end += text.at(end) == QLatin1Char('\\') ? 2 : 1;
            out += text.mid(i, end + 1 - i);
            i = end + 1;
        } else {
            out += c;
            ++i;
        }
    }
    return out;
}

// Every text the sources hand to qsTr() or tr(), and whether any call also
// passes it a count (its third argument). A call whose text isn't a literal
// can't be in a catalog, and is reported in `problems`.
static QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    static const QRegularExpression call(QString::fromLatin1(R"(\b(qsTr|tr)\s*\()"));
    static const QRegularExpression literal(QString::fromLatin1(R"(^\s*(["'])((?:\\.|(?!\1).)*)\1)"),
                                            QRegularExpression::DotMatchesEverythingOption);
    QMap<QString, bool> found;
    const QStringList filters{QStringLiteral("*.qml"), QStringLiteral("*.js"),
                              QStringLiteral("*.cpp"), QStringLiteral("*.h")};
    for (const QFileInfo &info : QDir(folder).entryInfoList(filters, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const bool cpp = info.suffix() == QLatin1String("cpp") || info.suffix() == QLatin1String("h");
        const QString code = withoutComments(QString::fromUtf8(file.readAll()), cpp);
        for (auto calls = call.globalMatch(code); calls.hasNext();) {
            const auto match = calls.next();
            qsizetype at = match.capturedEnd();
            const auto part = literal.match(code.mid(at));
            if (!part.hasMatch()) {
                *problems << info.fileName() + QStringLiteral(": not a literal: ")
                                 + code.mid(match.capturedStart(), 60);
                continue;
            }
            const QString text = part.captured(2).replace(QStringLiteral("\\\""), QStringLiteral("\""));
            at += part.capturedEnd();
            // The arguments after the text, up to the call's closing parenthesis.
            int depth = 0, commas = 0;
            for (; at < code.size(); ++at) {
                const QChar c = code.at(at);
                if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                    for (++at; at < code.size() && code.at(at) != c;
                         at += code.at(at) == QLatin1Char('\\') ? 2 : 1) { }
                } else if (c == QLatin1Char('(') || c == QLatin1Char('[') || c == QLatin1Char('{')) {
                    ++depth;
                } else if (c == QLatin1Char(')') || c == QLatin1Char(']') || c == QLatin1Char('}')) {
                    if (depth-- == 0)
                        break;
                } else if (c == QLatin1Char(',') && depth == 0) {
                    ++commas;
                }
            }
            found[text] = found.value(text) || commas >= 2;
        }
    }
    return found;
}

static QJsonObject readCatalog(const QString &path, QStringList *problems) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *problems << path + QStringLiteral(": can't be read");
        return {};
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (!document.isObject())
        *problems << path + QStringLiteral(": not a JSON object: ") + error.errorString();
    return document.object();
}

// The placeholders in a text, sorted: %1 to %9, and the count (%n).
static QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder(QStringLiteral("%L?[1-9n]"));
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// The letter "&" marks in a button label, as SquareDialogButton reads it.
static QString accessKey(const QString &label) {
    static const QRegularExpression marked(QStringLiteral("&([^&\\s])"));
    const auto match = marked.match(QString(label).remove(QStringLiteral("&&")));
    return match.hasMatch() ? match.captured(1).toUpper() : QString();
}

// What's wrong with the translations in `folder`, measured against its
// en.json: an unknown language, empty or broken translations, plural forms
// that don't fit the language's rule, and access keys the unsaved-changes
// prompt can't tell apart or bind. A string a catalog lacks is not a
// problem: the app shows the English meanwhile, so a new string never waits
// on 49 languages.
static QStringList catalogProblems(const QString &folder) {
    static const QStringList codes{
        "ar", "bg", "bn", "ca", "cs", "da", "de", "el", "es-MX", "et", "fa", "fi", "fil",
        "fr", "ga", "he", "hi", "hr", "hu", "id", "is", "it", "ja", "ko", "lt", "lv", "ms",
        "nl", "no", "pl", "pt", "pt-BR", "ro", "ru", "si", "sk", "sl", "sr", "sv", "sw",
        "ta", "th", "tr", "uk", "ur", "uz", "vi", "zh-CN", "zh-TW"};
    QStringList problems;
    const QJsonObject english = readCatalog(folder + QStringLiteral("/en.json"), &problems);
    for (const QFileInfo &file : QDir(folder).entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        const QString code = file.completeBaseName();
        if (code == QLatin1String("en"))
            continue;
        if (!codes.contains(code)) {
            problems << file.fileName() + QStringLiteral(": not one of Omarchy's language codes");
            continue;
        }
        const QJsonObject catalog = readCatalog(file.filePath(), &problems);

        // The categories the language's rule reaches, and "other" always.
        QSet<QString> categories{QStringLiteral("other"), Translator::pluralCategory(code, 1000000)};
        for (long long n = 0; n <= 1000; ++n)
            categories << Translator::pluralCategory(code, n);

        for (auto it = english.begin(); it != english.end(); ++it) {
            const QJsonValue translated = catalog.value(it.key());
            const QString where = code + QStringLiteral(": ") + it.key() + QStringLiteral(": ");
            if (translated.isUndefined())
                continue;
            if (it.value().isString()) {
                if (!translated.isString() || translated.toString().isEmpty())
                    problems << where + QStringLiteral("needs a translation");
                else if (placeholders(translated.toString()) != placeholders(it.key()))
                    problems << where + QStringLiteral("has other placeholders than the English");
                continue;
            }
            const QJsonObject forms = translated.toObject();
            const QStringList given = forms.keys();
            if (!translated.isObject() || QSet<QString>(given.begin(), given.end()) != categories) {
                QStringList wanted(categories.begin(), categories.end());
                wanted.sort();
                problems << where + QStringLiteral("needs exactly the plural forms ") + wanted.join(QStringLiteral(", "));
                continue;
            }
            for (auto form = forms.begin(); form != forms.end(); ++form) {
                if (!form.value().toString().contains(QStringLiteral("%n")))
                    problems << where + form.key() + QStringLiteral(" needs its %n");
            }
        }

        QStringList keys;
        for (const char *label : {"&Cancel", "&Discard", "&Save"}) {
            const QString translated = catalog.value(QLatin1String(label)).toString(QLatin1String(label));
            const QString key = accessKey(translated);
            if (key.isEmpty())
                problems << code + QStringLiteral(": ") + QLatin1String(label) + QStringLiteral(": needs an access key");
            else if (keys.contains(key))
                problems << code + QStringLiteral(": ") + QLatin1String(label) + QStringLiteral(": shares its access key");
            else if (QKeySequence(key).count() != 1 || QKeySequence(key)[0].key() == Qt::Key_unknown)
                problems << code + QStringLiteral(": ") + QLatin1String(label) + QStringLiteral(": has an access key Qt cannot bind");
            keys << key;
        }
    }
    return problems;
}

class OmatexTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(m_settingsDirectory.isValid());
        QQuickStyle::setStyle(QStringLiteral("Material"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                           m_settingsDirectory.path());
    }

    void countsWords() {
        QCOMPARE(Backend::countWords(QStringLiteral("one two-three don't 42")), 4);
        QCOMPARE(Backend::countWords(QStringLiteral("你好世界")), 4);
        QCOMPARE(Backend::countWords(QStringLiteral("你好 世界")), 4);
        QCOMPARE(Backend::countWords(QStringLiteral("中文 iPad AI")), 4);
        QCOMPARE(Backend::countWords(QStringLiteral("foo中bar")), 3);
        QCOMPARE(Backend::countWords(QStringLiteral("日本語テスト")), 6);
        QCOMPARE(Backend::countWords(QStringLiteral("你好，世界。")), 4);
        QCOMPARE(Backend::countWords(QStringLiteral("コーヒー")), 4);
        QCOMPARE(Backend::countWords(QStringLiteral("か\u3099")), 1); // が, decomposed
        QCOMPARE(Backend::countWords(QStringLiteral("𠀀𠀁 foo")), 3);
        QCOMPARE(Backend::countWords(QStringLiteral("안녕하세요 세계")), 2);
        QCOMPARE(Backend::countWords(QStringLiteral("foo--bar foo- -bar a'-b")), 6);
        QCOMPARE(Backend::countWords(QStringLiteral("foo-中bar")), 3);
        QCOMPARE(Backend::countWords(QStringLiteral("ｺｰﾋｰ")), 4);
        QCOMPARE(Backend::countWords(QStringLiteral("〆〼")), 2);
        QCOMPARE(Backend::countWords(QString()), 0);
    }

    void searchIgnoresDiacriticsTheQueryLeavesOut() {
        using Matches = QList<int>;
        const auto find = [](const QString &text, const QString &query) {
            return LatexHighlighter::findMatches(text, query);
        };

        // Plain letters find their accented forms, in either case.
        QCOMPARE(find(QStringLiteral("Țară și ŞTIRI"), QStringLiteral("tara")), Matches({0}));
        QCOMPARE(find(QStringLiteral("Țară și ŞTIRI"), QStringLiteral("si")), Matches({5}));
        QCOMPARE(find(QStringLiteral("Țară și ŞTIRI"), QStringLiteral("stiri")), Matches({8}));
        QCOMPARE(find(QStringLiteral("în câmp"), QStringLiteral("in camp")), Matches({0}));
        QCOMPARE(find(QStringLiteral("élève, Łódź, Straße"), QStringLiteral("eleve")), Matches({0}));
        QCOMPARE(find(QStringLiteral("élève, Łódź, Straße"), QStringLiteral("lodz")), Matches({7}));

        // An accented letter in the query matches only itself, though the
        // cedilla and comma-below forms of s and t are one letter.
        QCOMPARE(find(QStringLiteral("tara țară"), QStringLiteral("țară")), Matches({5}));
        QCOMPARE(find(QStringLiteral("tara Ţară"), QStringLiteral("țară")), Matches({5}));
        QCOMPARE(find(QStringLiteral("mama mamă"), QStringLiteral("mamă")), Matches({5}));

        // Scripts whose marks make different letters keep them.
        QCOMPARE(find(QStringLiteral("й и"), QStringLiteral("и")), Matches({2}));
        QCOMPARE(find(QStringLiteral("が か"), QStringLiteral("か")), Matches({2}));
        QCOMPARE(find(QStringLiteral("한 하"), QStringLiteral("하")), Matches({2}));

        // Letters beyond the Basic Multilingual Plane still ignore case.
        QCOMPARE(find(QStringLiteral("x 𐐀𐐁"), QStringLiteral("𐐨𐐩")), Matches({2}));
        QCOMPARE(find(QStringLiteral("x 𐐨𐐩"), QStringLiteral("𐐀𐐁")), Matches({2}));

        // Matches do not overlap, and a near miss does not hide the next one.
        QCOMPARE(find(QStringLiteral("aaa"), QStringLiteral("aa")), Matches({0}));
        QCOMPARE(find(QStringLiteral("tțara"), QStringLiteral("țara")), Matches({1}));
    }

    void restylesTheWholeDocumentWithItsLayoutFinished() {
        // Qt Quick's render thread lays out any block left without a layout,
        // starting the layout's timers from the wrong thread.
        QTextDocument document;
        document.setTextWidth(600);
        QStringList lines;
        for (int i = 0; i < 3000; ++i)
            lines << QStringLiteral("line %1 with **bold** and a [link](u)").arg(i);
        document.setPlainText(lines.join(QLatin1Char('\n')));
        LatexHighlighter highlighter(&document);
        document.documentLayout()->documentSize();

        const auto unlaidBlocks = [&document] {
            int count = 0;
            for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
                if (block.layout()->lineCount() == 0)
                    ++count;
            }
            return count;
        };
        highlighter.setSearch(QStringLiteral("line"), -1);
        QCOMPARE(unlaidBlocks(), 0);
        highlighter.setSearch(QString(), -1);
        QCOMPARE(unlaidBlocks(), 0);
        highlighter.setTheme(false, QString(), QString(), QString(), QString());
        QCOMPARE(unlaidBlocks(), 0);
    }

    void normalizesLinks() {
        QCOMPARE(Backend::normalizedLinkUrl(QStringLiteral("www.example.com/path")),
                 QStringLiteral("https://www.example.com/path"));
        QCOMPARE(Backend::normalizedLinkUrl(QStringLiteral("mailto:writer@example.com")),
                 QStringLiteral("mailto:writer@example.com"));
        QVERIFY(Backend::normalizedLinkUrl(QStringLiteral("example.com")).isEmpty());
        QVERIFY(Backend::normalizedLinkUrl(QStringLiteral("file:///tmp/private")).isEmpty());
    }

    void suggestsSafeNames() {
        QCOMPARE(Backend::suggestedFileName(QStringLiteral("My first draft\nBody")),
                 QStringLiteral("My first draft.tex"));
        QCOMPARE(Backend::suggestedFileName(QStringLiteral("A/B")), QStringLiteral("A-B.tex"));
        QCOMPARE(Backend::suggestedFileName(QString()), QStringLiteral("Untitled.tex"));
        // A LaTeX document is named by its title, not its \documentclass line.
        QCOMPARE(Backend::suggestedFileName(QStringLiteral("\\documentclass{article}\n\\title{On Rings}")),
                 QStringLiteral("On Rings.tex"));
        QCOMPARE(Backend::suggestedFileName(QStringLiteral("\\documentclass{article}")),
                 QStringLiteral("Untitled.tex"));
        QCOMPARE(Backend::suggestedFileName(QStringLiteral("Already.tex")),
                 QStringLiteral("Already.tex"));
    }

    void answersHelpBeforeOpeningAWindow() {
        const QString usage = Cli::usage();
        QVERIFY(usage.contains(QStringLiteral("omatex [FILE]")));
        QVERIFY(usage.contains(QStringLiteral("-h, --help")));

        const auto answer = [](const QStringList &arguments) {
            return Cli::handleArguments(QStringList{QStringLiteral("omatex")} + arguments);
        };
        QCOMPARE(answer({QStringLiteral("--help")}), std::optional<int>(0));
        QCOMPARE(answer({QStringLiteral("-h")}), std::optional<int>(0));

        // Everything else is the app's: no arguments, a file, and Qt's own
        // options, which a leading dash must not turn into an error.
        QCOMPARE(answer({}), std::nullopt);
        QCOMPARE(answer({QStringLiteral("draft.md")}), std::nullopt);
        QCOMPARE(answer({QStringLiteral("-platform"), QStringLiteral("offscreen")}),
                 std::nullopt);
        QCOMPARE(answer({QStringLiteral("-notes.md")}), std::nullopt);
    }

    void printsInPointsNotPixels() {
        QFont editorFont;
        editorFont.setPixelSize(20);
        const QFont printed = Backend::printFont(editorFont, 96.0);
        QCOMPARE(printed.pixelSize(), -1);
        QCOMPARE(printed.pointSizeF(), 15.0);
        QCOMPARE(Backend::printFont(editorFont, 0.0).pointSizeF(), 15.0);

        QFont pointFont;
        pointFont.setPointSizeF(11.0);
        QCOMPARE(Backend::printFont(pointFont, 144.0).pointSizeF(), 11.0);
    }

    void keepsNotoFromCrowdingTheFontList() {
        const QStringList fonts = Backend::selectableFontFamilies({
            QStringLiteral("Noto Sans Devanagari"), QStringLiteral("Liberation Serif"),
            QStringLiteral("Noto Serif"), QStringLiteral("Noto Sans Tamil UI"),
            QStringLiteral("adwaita Sans"), QStringLiteral("IBM Plex Mono"),
            QStringLiteral("Noto Sans"), QStringLiteral("Noto Sans Mono"),
            QStringLiteral("Liberation Serif"), QStringLiteral("Monospace"),
            QStringLiteral("Standard Symbols PS"), QStringLiteral("D050000L"),
            QStringLiteral("Noto Color Emoji"), QStringLiteral("Nimbus Sans [UKWN]"),
            QStringLiteral("Nimbus Sans [URW ]")});
        QCOMPARE(fonts, QStringList({QStringLiteral("IBM Plex Mono"),
                                     QStringLiteral("adwaita Sans"),
                                     QStringLiteral("Liberation Serif"),
                                     QStringLiteral("Nimbus Sans"),
                                     QStringLiteral("Noto Sans"),
                                     QStringLiteral("Noto Sans Mono"),
                                     QStringLiteral("Noto Serif")}));
    }

    void remembersEditorFont() {
        const QString installed = Backend().availableFonts().value(1);
        QVERIFY(!installed.isEmpty());

        {
            Backend backend;
            QCOMPARE(backend.editorFont(), Backend::defaultEditorFont());
            QSignalSpy fontSpy(&backend, &Backend::editorFontChanged);
            backend.setEditorFont(installed);
            QCOMPARE(fontSpy.count(), 1);
        }

        QCOMPARE(Backend().editorFont(), installed);

        // A remembered font that has since been uninstalled falls back.
        QSettings().setValue(QStringLiteral("editor/font"), QStringLiteral("No Such Font"));
        QCOMPARE(Backend().editorFont(), Backend::defaultEditorFont());
        QSettings().remove(QStringLiteral("editor/font"));
    }

    void readsGitStatus() {
        static const char raw[] =
            "# branch.oid 1234\0"
            "# branch.head main\0"
            "# branch.upstream origin/main\0"
            "# branch.ab +2 -1\0"
            "1 M. N... 100644 100644 100644 aaa bbb notes/today.md\0"
            "1 .M N... 100644 100644 100644 aaa bbb notes/with space.md\0"
            "2 R. N... 100644 100644 100644 aaa bbb R100 moved.md\0was.md\0"
            "u UU N... 100644 100644 100644 100644 aaa bbb ccc both.md\0"
            "? drafts/\0"
            "? idea.md\0";
        const QByteArray porcelain(raw, sizeof(raw) - 1);
        const GitStatus::State state = GitStatus::parse(porcelain);
        QVERIFY(state.isRepo);
        QCOMPARE(state.branch, QStringLiteral("main"));
        QCOMPARE(state.upstream, QStringLiteral("origin/main"));
        QCOMPARE(state.ahead, 2);
        QCOMPARE(state.behind, 1);
        QCOMPARE(state.staged, 2);
        QCOMPARE(state.unstaged, 1);
        QCOMPARE(state.untracked, 2);
        QCOMPARE(state.conflicts, 1);
        QCOMPARE(state.files.value(QStringLiteral("notes/with space.md")), QStringLiteral("M"));
        QCOMPARE(state.files.value(QStringLiteral("moved.md")), QStringLiteral("R"));
        // A rename's old path is part of its record, not a change of its own.
        QVERIFY(!state.files.contains(QStringLiteral("was.md")));
        QCOMPARE(state.files.value(QStringLiteral("both.md")), QStringLiteral("!"));
        QCOMPARE(state.files.value(QStringLiteral("idea.md")), QStringLiteral("U"));

        const QHash<QString, QString> marked = GitStatus::withFolders(state.files);
        QCOMPARE(marked.value(QStringLiteral("notes")), QStringLiteral("M"));
        QCOMPARE(marked.value(QStringLiteral("drafts")), QStringLiteral("U"));

        const GitStatus::State detached = GitStatus::parse(QByteArray("# branch.head (detached)\0", 24));
        QVERIFY(detached.branch.isEmpty());
    }

    void marksFoldersWithTheMostPressingChange() {
        const QHash<QString, QString> marked = GitStatus::withFolders({
            {QStringLiteral("a/b/new.md"), QStringLiteral("U")},
            {QStringLiteral("a/b/gone.md"), QStringLiteral("D")},
            {QStringLiteral("a/edited.md"), QStringLiteral("M")},
        });
        QCOMPARE(marked.value(QStringLiteral("a/b")), QStringLiteral("D"));
        QCOMPARE(marked.value(QStringLiteral("a")), QStringLiteral("D"));
        QCOMPARE(marked.value(QStringLiteral("a/edited.md")), QStringLiteral("M"));
    }

    void quotesWordsForTheShell() {
        QCOMPARE(GitStatus::shellQuote(QStringLiteral("notes.md")), QStringLiteral("notes.md"));
        QCOMPARE(GitStatus::shellQuote(QStringLiteral("my notes.md")), QStringLiteral("'my notes.md'"));
        QCOMPARE(GitStatus::shellQuote(QStringLiteral("it's.md")), QStringLiteral("'it'\\''s.md'"));
        QCOMPARE(GitStatus::shellQuote(QStringLiteral("$(rm).md")), QStringLiteral("'$(rm).md'"));
    }

    void suggestsGitCommandsForTheState() {
        const auto commands = [](const QVariantList &list) {
            QStringList out;
            for (const QVariant &entry : list)
                out << entry.toMap().value(QStringLiteral("command")).toString();
            return out;
        };

        GitStatus::State none;
        QCOMPARE(commands(Backend::gitSuggestions(none, QString(), QString())),
                 QStringList{QStringLiteral("git init")});

        GitStatus::State edited;
        edited.isRepo = true;
        edited.branch = QStringLiteral("main");
        edited.upstream = QStringLiteral("origin/main");
        edited.unstaged = 1;
        QStringList list = commands(Backend::gitSuggestions(edited, QStringLiteral("notes.md"), QStringLiteral("M")));
        QCOMPARE(list.first(), QStringLiteral("git diff -- notes.md"));
        QVERIFY(list.contains(QStringLiteral("git add -- notes.md")));
        QVERIFY(list.contains(QStringLiteral("git commit -am \"\"")));
        QVERIFY(!list.contains(QStringLiteral("git push")));

        GitStatus::State staged = edited;
        staged.unstaged = 0;
        staged.staged = 2;
        staged.ahead = 1;
        const QVariantList stagedList = Backend::gitSuggestions(staged, QString(), QString());
        list = commands(stagedList);
        const int commit = int(list.indexOf(QStringLiteral("git commit -m \"\"")));
        QVERIFY(commit >= 0);
        // The caret lands between the quotes, ready for the message.
        QCOMPARE(stagedList.at(commit).toMap().value(QStringLiteral("caretBack")).toInt(), 1);
        QVERIFY(list.contains(QStringLiteral("git push")));

        GitStatus::State unpublished = edited;
        unpublished.upstream.clear();
        unpublished.branch = QStringLiteral("my branch");
        list = commands(Backend::gitSuggestions(unpublished, QString(), QString()));
        QVERIFY(list.contains(QStringLiteral("git push -u origin 'my branch'")));

        GitStatus::State conflicted = edited;
        conflicted.conflicts = 1;
        list = commands(Backend::gitSuggestions(conflicted, QString(), QString()));
        QCOMPARE(list.first(), QStringLiteral("git diff --name-only --diff-filter=U"));
    }

    void writesTheTerminalSchemeFromFootColours() {
        const QString scheme = Backend::terminalColorScheme(QStringLiteral(
            "[main]\nfont=x\n[colors-dark]\nforeground=c0caf5\nbackground=1a1b26\n"
            "regular1=f7768e\nbright1=ff899d\n# comment\n"));
        QVERIFY(scheme.contains(QStringLiteral("[Background]\nBold=false\nColor=26,27,38\n")));
        QVERIFY(scheme.contains(QStringLiteral("[Foreground]\nBold=false\nColor=192,202,245\n")));
        QVERIFY(scheme.contains(QStringLiteral("[Color1]\nBold=false\nColor=247,118,142\n")));
        QVERIFY(scheme.contains(QStringLiteral("[Color1Intense]\nBold=false\nColor=255,137,157\n")));
        // What the theme leaves out comes from xterm's palette.
        QVERIFY(scheme.contains(QStringLiteral("[Color2]\nBold=false\nColor=0,205,0\n")));
        QVERIFY(scheme.contains(QStringLiteral("Description=Omarchy")));
        QVERIFY(Backend::terminalColorScheme(QStringLiteral("[main]\nfont=x\n")).isEmpty());
    }

    void tokenizesLatex() {
        using K = LatexHighlighter::Kind;
        int state = LatexHighlighter::Text;
        const QString line = QStringLiteral("\\section{Intro} text $x^2$ % note");
        const auto tokens = LatexHighlighter::tokens(line, state);
        QCOMPARE(state, int(LatexHighlighter::Text));
        const auto has = [&tokens](K kind, int start, int length) {
            return tokens.contains(LatexHighlighter::Token{kind, start, length});
        };
        QVERIFY(has(K::Command, 0, 8));
        QVERIFY(has(K::Heading, 9, 5));
        QVERIFY(has(K::MathDelimiter, 21, 1));
        QVERIFY(has(K::Math, 22, 3));
        QVERIFY(has(K::Comment, 27, 6));

        // An escaped percent is text, not a comment.
        state = LatexHighlighter::Text;
        const auto escaped = LatexHighlighter::tokens(QStringLiteral("50\\% off"), state);
        QVERIFY(std::none_of(escaped.cbegin(), escaped.cend(),
                             [](const auto &token) { return token.kind == K::Comment; }));
    }

    void carriesMathAndVerbatimAcrossLines() {
        using K = LatexHighlighter::Kind;
        int state = LatexHighlighter::Text;
        LatexHighlighter::tokens(QStringLiteral("\\begin{align}"), state);
        QCOMPARE(state, LatexHighlighter::MathEnvironment
                            + int(LatexHighlighter::mathEnvironments().indexOf(QStringLiteral("align"))));
        const auto inside = LatexHighlighter::tokens(QStringLiteral("a &= b \\\\"), state);
        QCOMPARE(inside.first(), (LatexHighlighter::Token{K::Math, 0, 9}));
        LatexHighlighter::tokens(QStringLiteral("\\end{align}"), state);
        QCOMPARE(state, int(LatexHighlighter::Text));

        LatexHighlighter::tokens(QStringLiteral("\\["), state);
        QCOMPARE(state, int(LatexHighlighter::BracketMath));
        LatexHighlighter::tokens(QStringLiteral("x \\]"), state);
        QCOMPARE(state, int(LatexHighlighter::Text));

        LatexHighlighter::tokens(QStringLiteral("\\begin{verbatim}"), state);
        QVERIFY(LatexHighlighter::isVerbatim(state));
        const auto literal = LatexHighlighter::tokens(QStringLiteral("$ not math % nor comment"), state);
        QCOMPARE(literal.size(), 1);
        QCOMPARE(literal.first().kind, K::Verbatim);
        LatexHighlighter::tokens(QStringLiteral("\\end{verbatim}"), state);
        QCOMPARE(state, int(LatexHighlighter::Text));

        // A blank line ends a paragraph and any inline math left open.
        LatexHighlighter::tokens(QStringLiteral("open $x"), state);
        QCOMPARE(state, int(LatexHighlighter::InlineMath));
        LatexHighlighter::tokens(QString(), state);
        QCOMPARE(state, int(LatexHighlighter::Text));
    }

    void findsUrlsInLatex() {
        const QString text = QStringLiteral("see \\href{https://a.b}{here} and \\url{http://c.d}");
        QCOMPARE(LatexHighlighter::urlAt(text, 6), QStringLiteral("https://a.b"));
        QCOMPARE(LatexHighlighter::urlAt(text, 25), QStringLiteral("https://a.b"));
        QCOMPARE(LatexHighlighter::urlAt(text, 40), QStringLiteral("http://c.d"));
        QVERIFY(LatexHighlighter::urlAt(text, 1).isEmpty());
    }

    void findsTheMainFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QDir(dir.path()).mkdir(QStringLiteral("chapters"));
        writeFile(dir.filePath(QStringLiteral("thesis.tex")),
                  "\\documentclass{book}\n\\begin{document}\n\\include{chapters/one}\n\\end{document}\n");
        writeFile(dir.filePath(QStringLiteral("notes.tex")), "% \\documentclass{article}\nnotes\n");
        writeFile(dir.filePath(QStringLiteral("chapters/one.tex")), "\\chapter{One}\n");
        writeFile(dir.filePath(QStringLiteral("chapters/two.tex")), "% !TEX root = ../thesis.tex\n");

        const QString thesis = QDir::cleanPath(dir.filePath(QStringLiteral("thesis.tex")));
        QCOMPARE(LatexBuild::findMainFile(thesis), thesis);
        QCOMPARE(LatexBuild::findMainFile(dir.filePath(QStringLiteral("chapters/one.tex"))), thesis);
        QCOMPARE(LatexBuild::findMainFile(dir.filePath(QStringLiteral("chapters/two.tex"))), thesis);
        // A commented-out \documentclass makes no main file of its own.
        QCOMPARE(LatexBuild::findMainFile(dir.filePath(QStringLiteral("notes.tex"))), thesis);
    }

    void picksTheEngine() {
        QCOMPARE(LatexBuild::engineFor(QStringLiteral("\\documentclass{article}")), QStringLiteral("pdflatex"));
        QCOMPARE(LatexBuild::engineFor(QStringLiteral("\\usepackage{fontspec}")), QStringLiteral("xelatex"));
        QCOMPARE(LatexBuild::engineFor(QStringLiteral("\\usepackage[math-style=ISO]{unicode-math}")),
                 QStringLiteral("xelatex"));
        QCOMPARE(LatexBuild::engineFor(QStringLiteral("%\\usepackage{fontspec}")), QStringLiteral("pdflatex"));
        QCOMPARE(LatexBuild::engineFor(QStringLiteral("% !TEX program = lualatex\n\\usepackage{fontspec}")),
                 QStringLiteral("lualatex"));
        QVERIFY(LatexBuild::arguments(QStringLiteral("xelatex"), QStringLiteral("a.tex")).contains(QStringLiteral("-pdfxe")));
        QCOMPARE(LatexBuild::arguments(QStringLiteral("pdflatex"), QStringLiteral("a.tex")).last(), QStringLiteral("a.tex"));
    }

    void readsErrorsFromTheLog() {
        const QString log = QStringLiteral(
            "(./main.tex\n"
            "./chap/one.tex:1: Undefined control sequence.\n"
            "l.1 Capitolo uno \\undefinedcmd\n"
            "./main.tex:12: Missing $ inserted.\n"
            "./chap/one.tex:1: Undefined control sequence.\n");
        const QVariantList errors = LatexBuild::parseErrors(log, QStringLiteral("/proj"));
        QCOMPARE(errors.size(), 2);
        const QVariantMap first = errors.first().toMap();
        QCOMPARE(first.value(QStringLiteral("file")).toString(), QStringLiteral("/proj/chap/one.tex"));
        QCOMPARE(first.value(QStringLiteral("line")).toInt(), 1);
        QCOMPARE(first.value(QStringLiteral("message")).toString(), QStringLiteral("Undefined control sequence."));
        QCOMPARE(errors.last().toMap().value(QStringLiteral("line")).toInt(), 12);
    }

    void readsWarningsWithTheFileTheyCameFrom() {
        const QString log = QStringLiteral(
            "This is pdfTeX\n"
            "(./main.tex\n"
            "LaTeX2e <2025-11-01>\n"
            "(/opt/texlive/texmf-dist/tex/latex/base/article.cls\n"
            "Document Class: article (standard LaTeX document class)\n"
            ")\n"
            "\n"
            "LaTeX Warning: Reference `nolabel' on page 1 undefined on input line 28.\n"
            "\n"
            "Package hyperref Warning: Token not allowed in a PDF string (Unicode):\n"
            "(hyperref)                removing `math shift' on input line 9.\n"
            "\n"
            "(./chap/one.tex\n"
            "./chap/one.tex:1: Undefined control sequence.\n"
            "l.1 Capitolo \\undefinedcmd\n"
            "                           (an unclosed parenthesis in the text\n"
            "\n"
            "LaTeX Warning: Reference `other' on page 1 undefined on input line 3.\n"
            "\n"
            ")\n"
            "Overfull \\hbox (210.1pt too wide) in paragraph at lines 28--30\n"
            "[]\\OT1/cmr/m/n/10.95 Vedi [] (e [[]]. []\n"
            "\n"
            "[1] (.omatex/main.aux) )\n");
        const QVariantList issues = LatexBuild::parseLog(log, QStringLiteral("/proj"),
                                                         QStringLiteral("/proj/main.tex"));
        const auto at = [&issues](int i, const QString &key) {
            return issues.at(i).toMap().value(key);
        };
        QCOMPARE(issues.size(), 5);
        // Errors come first.
        QCOMPARE(at(0, QStringLiteral("severity")).toString(), QStringLiteral("error"));
        QCOMPARE(at(0, QStringLiteral("file")).toString(), QStringLiteral("/proj/chap/one.tex"));
        QCOMPARE(at(1, QStringLiteral("file")).toString(), QStringLiteral("/proj/main.tex"));
        QCOMPARE(at(1, QStringLiteral("line")).toInt(), 28);
        QCOMPARE(at(1, QStringLiteral("message")).toString(), QStringLiteral("Reference `nolabel' on page 1 undefined"));
        QCOMPARE(at(2, QStringLiteral("line")).toInt(), 9);
        QVERIFY(at(2, QStringLiteral("message")).toString().endsWith(QStringLiteral("removing `math shift'")));
        // Inside the included file, despite the parenthesis its quoted line
        // leaves open.
        QCOMPARE(at(3, QStringLiteral("file")).toString(), QStringLiteral("/proj/chap/one.tex"));
        QCOMPARE(at(3, QStringLiteral("line")).toInt(), 3);
        // Back in the main file once the chapter closes.
        QCOMPARE(at(4, QStringLiteral("severity")).toString(), QStringLiteral("badbox"));
        QCOMPARE(at(4, QStringLiteral("file")).toString(), QStringLiteral("/proj/main.tex"));
        QCOMPARE(at(4, QStringLiteral("line")).toInt(), 28);
    }

    void readsChktexAdvice() {
        const QVariantList checks = LatexBuild::parseChktex(QStringLiteral(
            "main.tex\t3\t24\t2\tNon-breaking space (`~') should have been used.\n"
            "chap/inc.tex\t1\t9\t11\tYou should use \\ldots to achieve an ellipsis.\n"
            "garbage line\n"),
            QStringLiteral("/proj"));
        QCOMPARE(checks.size(), 2);
        const QVariantMap first = checks.at(0).toMap();
        QCOMPARE(first.value(QStringLiteral("file")).toString(), QStringLiteral("/proj/main.tex"));
        QCOMPARE(first.value(QStringLiteral("line")).toInt(), 3);
        QCOMPARE(first.value(QStringLiteral("column")).toInt(), 24);
        QCOMPARE(first.value(QStringLiteral("severity")).toString(), QStringLiteral("check"));
        QCOMPARE(checks.at(1).toMap().value(QStringLiteral("file")).toString(), QStringLiteral("/proj/chap/inc.tex"));
        QVERIFY(LatexBuild::chktexArguments(QStringLiteral("main.tex")).contains(QStringLiteral("-n12")));
    }

    void addsChktexAdviceAfterABuild() {
        if (QStandardPaths::findExecutable(QStringLiteral("latexmk")).isEmpty()
                || QStandardPaths::findExecutable(QStringLiteral("chktex")).isEmpty())
            QSKIP("latexmk or chktex is not installed");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath(QStringLiteral("main.tex")),
                  "\\documentclass{article}\n\\begin{document}\nSee 1-10 and \"this\".\n\\end{document}\n");
        LatexBuild build;
        build.setSourceFile(dir.filePath(QStringLiteral("main.tex")));
        build.compile();
        QTRY_COMPARE_WITH_TIMEOUT(build.state(), QStringLiteral("succeeded"), 60000);
        QTRY_VERIFY_WITH_TIMEOUT(build.checkCount() >= 2, 10000);
        QCOMPARE(build.warningCount(), 0);
        QVERIFY(build.errors().isEmpty());
        const QVariantMap last = build.issues().last().toMap();
        QCOMPARE(last.value(QStringLiteral("line")).toInt(), 3);
    }

    void readsSynctexAnswers() {
        const QVariantMap box = LatexBuild::parseSynctexView(QStringLiteral(
            "This is SyncTeX command line utility, version 1.5\nSyncTeX result begin\nOutput:main.pdf\n"
            "Page:2\nx:303.0\ny:354.8\nh:272.5\nv:364.5\nW:211.5\nH:26.5\nbefore:\noffset:-1\n"
            "Output:main.pdf\nPage:3\nx:1\ny:1\nh:1\nv:1\nW:1\nH:1\nSyncTeX result end\n"));
        QCOMPARE(box.value(QStringLiteral("page")).toInt(), 1);
        QCOMPARE(box.value(QStringLiteral("x")).toDouble(), 272.5);
        QCOMPARE(box.value(QStringLiteral("y")).toDouble(), 338.0);
        QCOMPARE(box.value(QStringLiteral("width")).toDouble(), 211.5);
        QCOMPARE(box.value(QStringLiteral("height")).toDouble(), 26.5);
        QVERIFY(LatexBuild::parseSynctexView(QStringLiteral("SyncTeX result begin\nSyncTeX result end\n")).isEmpty());

        const QVariantMap place = LatexBuild::parseSynctexEdit(QStringLiteral(
            "SyncTeX result begin\nOutput:main.pdf\nInput:/proj/./chap/one.tex\nLine:20\nColumn:-1\n"),
            QStringLiteral("/proj"));
        QCOMPARE(place.value(QStringLiteral("file")).toString(), QStringLiteral("/proj/chap/one.tex"));
        QCOMPARE(place.value(QStringLiteral("line")).toInt(), 20);
    }

    void templatesCompileCleanly() {
        // /doc and /slides, what Ctrl+T offers an empty document, build as
        // they are: no errors and no warnings.
        if (QStandardPaths::findExecutable(QStringLiteral("latexmk")).isEmpty())
            QSKIP("latexmk is not installed");
        Backend backend;
        int found = 0;
        for (const QVariant &value : backend.snippets()) {
            const QVariantMap snippet = value.toMap();
            const QString trigger = snippet.value(QStringLiteral("trigger")).toString();
            if (trigger != QLatin1String("doc") && trigger != QLatin1String("slides"))
                continue;
            ++found;
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QString body = snippet.value(QStringLiteral("body")).toString();
            body.replace(QStringLiteral("{{cursor}}"), QStringLiteral("Prova"));
            writeFile(dir.filePath(QStringLiteral("main.tex")), body.toUtf8());
            LatexBuild build;
            build.setSourceFile(dir.filePath(QStringLiteral("main.tex")));
            build.compile();
            QTRY_VERIFY_WITH_TIMEOUT(build.state() != QLatin1String("running"), 90000);
            QVERIFY2(build.state() == QLatin1String("succeeded"),
                     qPrintable(trigger + QStringLiteral(": ") + QJsonDocument::fromVariant(build.issues()).toJson()));
            // chktex's advice comes a moment after the build.
            QTest::qWait(2000);
            QVERIFY2(build.issues().isEmpty(),
                     qPrintable(trigger + QStringLiteral(": ") + QJsonDocument::fromVariant(build.issues()).toJson()));
        }
        QCOMPARE(found, 2);
    }

    void offersTemplatesForAnEmptyDocument() {
        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *panel = window->findChild<QObject *>(QStringLiteral("tipsPanel"));
        QVERIFY(editor);
        QVERIFY(panel);
        QMetaObject::invokeMethod(editor, "forceActiveFocus");

        QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
        QTRY_VERIFY(panel->property("opened").toBool());
        QCOMPARE(panel->property("heading").toString(), QStringLiteral("A new document"));
        QCOMPARE(panel->property("commands").toList().size(), 2);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!panel->property("opened").toBool());
        const QString text = editor->property("text").toString();
        QVERIFY(text.startsWith(QStringLiteral("\\documentclass[11pt,a4paper]{article}")));
        // The caret waits in the title.
        const int caret = editor->property("cursorPosition").toInt();
        QCOMPARE(text.mid(caret - 7, 8), QStringLiteral("\\title{}"));
    }

    void ctrlReturnCompilesFromTheEditor() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath(QStringLiteral("main.tex")), "\\documentclass{article}\n\\begin{document}\nHi\n\\end{document}\n");
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());
        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        backend.open(QUrl::fromLocalFile(dir.filePath(QStringLiteral("main.tex"))));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        QTRY_VERIFY(editor->property("activeFocus").toBool());
        auto *build = backend.build();
        QTRY_VERIFY_WITH_TIMEOUT(build->state() != QLatin1String("running"), 90000);

        QTest::qWait(1500);
        QTRY_VERIFY_WITH_TIMEOUT(build->state() != QLatin1String("running"), 90000);
        const int revision = build->pdfRevision();
        auto *pages = window->findChild<QQuickItem *>(QStringLiteral("pdfPages"));
        QVERIFY(pages);
        const auto grabPages = [window, pages] {
            const QRectF area = pages->mapRectToScene(QRectF(0, 0, pages->width(), pages->height()));
            return window->grabWindow().copy(area.toRect());
        };
        QTest::qWait(500);
        const QImage before = grabPages();

        // An edit, then Ctrl+Return straight away: the pane shows it.
        editor->setProperty("cursorPosition", 42);
        QTest::keyClick(window, Qt::Key_X);
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(build->state(), QStringLiteral("running"));
        QTRY_VERIFY_WITH_TIMEOUT(build->state() != QLatin1String("running"), 90000);
        QVERIFY(build->pdfRevision() > revision);
        QTest::qWait(500);
        QVERIFY(grabPages() != before);
    }

    void choosesTheEngineAndBuildsFromScratch() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QDir(dir.path()).mkpath(QStringLiteral(".omatex"));
        QDir(dir.path()).mkpath(QStringLiteral("chap"));
        writeFile(dir.filePath(QStringLiteral("main.tex")), "\\documentclass{article}\n\\begin{document}\n\\input{chap/a}\n\\end{document}\n");
        writeFile(dir.filePath(QStringLiteral("other.tex")), "\\documentclass{article}\n\\usepackage{fontspec}\n\\begin{document}\\end{document}\n");
        writeFile(dir.filePath(QStringLiteral("chap/a.tex")), "Text.");
        writeFile(dir.filePath(QStringLiteral(".omatex/main.aux")), "stale");
        const QString main = QDir::cleanPath(dir.filePath(QStringLiteral("main.tex")));
        const QString other = QDir::cleanPath(dir.filePath(QStringLiteral("other.tex")));
        const auto cleanup = qScopeGuard([] { QSettings().remove(QStringLiteral("build")); });

        LatexBuild build;
        build.setSourceFile(dir.filePath(QStringLiteral("chap/a.tex")));
        QCOMPARE(build.mainFile(), main);
        QCOMPARE(build.engineChoice(), QStringLiteral("auto"));
        QCOMPARE(build.detectedEngine(), QStringLiteral("pdflatex"));

        // A choice made in the tree holds when the build looks again.
        build.chooseMainFile(other);
        QCOMPARE(build.mainFile(), other);
        QCOMPARE(build.detectedEngine(), QStringLiteral("xelatex"));
        build.compile();
        QCOMPARE(build.mainFile(), other);
        QTRY_VERIFY_WITH_TIMEOUT(build.state() != QLatin1String("running"), 90000);
        build.chooseMainFile(other);
        QCOMPARE(build.mainFile(), main);

        // Choosing an engine builds with it, from scratch.
        QSignalSpy engineChanged(&build, &LatexBuild::engineChanged);
        build.chooseEngine(QStringLiteral("lualatex"));
        QCOMPARE(engineChanged.size(), 1);
        QCOMPARE(build.engineChoice(), QStringLiteral("lualatex"));
        QCOMPARE(build.engine(), QStringLiteral("lualatex"));
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral(".omatex/main.aux"))));
        QTRY_VERIFY_WITH_TIMEOUT(build.state() != QLatin1String("running"), 90000);

        build.chooseEngine(QStringLiteral("auto"));
        QCOMPARE(build.engineChoice(), QStringLiteral("auto"));
        QTRY_VERIFY_WITH_TIMEOUT(build.state() != QLatin1String("running"), 90000);
        QCOMPARE(build.engine(), QStringLiteral("pdflatex"));
    }

    void compilesAProject() {
        if (QStandardPaths::findExecutable(QStringLiteral("latexmk")).isEmpty())
            QSKIP("latexmk is not installed");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath(QStringLiteral("main.tex")),
                  "\\documentclass{article}\n\\begin{document}\nHello $x^2$.\n\\end{document}\n");
        LatexBuild build;
        QSignalSpy pdf(&build, &LatexBuild::pdfChanged);
        build.setSourceFile(dir.filePath(QStringLiteral("main.tex")));
        build.compile();
        QCOMPARE(build.state(), QStringLiteral("running"));
        QTRY_COMPARE_WITH_TIMEOUT(build.state(), QStringLiteral("succeeded"), 60000);
        QVERIFY(build.errors().isEmpty());
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("main.pdf"))));
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral(".omatex/main.log"))));
        QCOMPARE(build.pdfUrl(), QUrl::fromLocalFile(dir.filePath(QStringLiteral("main.pdf"))));
        QVERIFY(build.pdfRevision() > 0);
        if (!QStandardPaths::findExecutable(QStringLiteral("synctex")).isEmpty()) {
            const QVariantMap box = build.forwardSearch(dir.filePath(QStringLiteral("main.tex")), 3, 0);
            QCOMPARE(box.value(QStringLiteral("page")).toInt(), 0);
            const QVariantMap back = build.inverseSearch(
                0, box.value(QStringLiteral("x")).toDouble() + 2, box.value(QStringLiteral("y")).toDouble() + 2);
            QCOMPARE(back.value(QStringLiteral("line")).toInt(), 3);
            QCOMPARE(QFileInfo(back.value(QStringLiteral("file")).toString()).fileName(), QStringLiteral("main.tex"));
        }

        writeFile(dir.filePath(QStringLiteral("main.tex")),
                  "\\documentclass{article}\n\\begin{document}\n\\nosuchcommand\n\\end{document}\n");
        build.compile();
        QTRY_COMPARE_WITH_TIMEOUT(build.state(), QStringLiteral("failed"), 60000);
        QCOMPARE(build.errors().first().toMap().value(QStringLiteral("line")).toInt(), 3);
    }

    void readsSnippets() {
        const QVariantList snippets = Backend::parseSnippets(R"([
            {"trigger": "sig", "body": "Regards,\n{{cursor}}"},
            {"trigger": "two words", "body": "skipped"},
            {"trigger": "nobody"},
            {"trigger": "lbl", "label": "With label", "body": "x"}
        ])");
        QCOMPARE(snippets.size(), 2);
        QCOMPARE(snippets.at(0).toMap().value("label").toString(), QStringLiteral("sig"));
        QCOMPARE(snippets.at(1).toMap().value("label").toString(), QStringLiteral("With label"));
        QVERIFY(Backend::parseSnippets("not json").isEmpty());

        // The user's own replace a built-in of the same trigger and add the rest.
        const QString folder = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
            + QStringLiteral("/omatex");
        QDir().mkpath(folder);
        QFile file(folder + QStringLiteral("/snippets.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"([{"trigger": "frac", "body": "mine"}, {"trigger": "zz", "body": "new"}])");
        file.close();
        auto cleanup = qScopeGuard([&file] { file.remove(); });
        const QVariantList merged = Backend().snippets();
        const auto bodyOf = [&merged](const QString &trigger) {
            for (const QVariant &item : merged) {
                if (item.toMap().value("trigger").toString() == trigger)
                    return item.toMap().value("body").toString();
            }
            return QString();
        };
        QCOMPARE(bodyOf(QStringLiteral("frac")), QStringLiteral("mine"));
        QCOMPARE(bodyOf(QStringLiteral("zz")), QStringLiteral("new"));
        QCOMPARE(bodyOf(QStringLiteral("eq")), QStringLiteral("\\begin{equation}\n  {{cursor}}\n\\end{equation}"));
    }

    void cyclesColumnWidth() {
        QSettings().remove(QStringLiteral("editor/columnChars"));
        Backend backend;
        QCOMPARE(backend.columnChars(), 65);
        QSignalSpy changed(&backend, &Backend::columnCharsChanged);
        backend.cycleColumnWidth();
        QCOMPARE(backend.columnChars(), 85);
        QCOMPARE(Backend().columnChars(), 85);
        backend.cycleColumnWidth();
        backend.cycleColumnWidth();
        QCOMPARE(backend.columnChars(), 0);
        backend.cycleColumnWidth();
        QCOMPARE(backend.columnChars(), 65);
        QCOMPARE(changed.count(), 4);
        QSettings().remove(QStringLiteral("editor/columnChars"));
    }

    void readsTheTouchpadScrollFactor() {
        const QString key = QStringLiteral("editor/touchpadScrollFactor");
        QSettings().remove(key);
        QCOMPARE(Backend().touchpadScrollFactor(), 2.0);
        QSettings().setValue(key, 3.5);
        QCOMPARE(Backend().touchpadScrollFactor(), 3.5);
        // Out of reason is held to the nearest sensible speed, and nonsense
        // leaves the default.
        QSettings().setValue(key, 100);
        QCOMPARE(Backend().touchpadScrollFactor(), 8.0);
        QSettings().setValue(key, QStringLiteral("fast"));
        QCOMPARE(Backend().touchpadScrollFactor(), 2.0);
        QSettings().remove(key);
    }

    void undoesAnEditInOneStep() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);

        editor->setProperty("text", QStringLiteral("hello world"));
        QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 0), Q_ARG(int, 5));
        QMetaObject::invokeMethod(editor, "wrapCommand", Q_ARG(QVariant, QStringLiteral("textbf")));
        QCOMPARE(editor->property("text").toString(), QStringLiteral("\\textbf{hello} world"));
        QMetaObject::invokeMethod(editor, "undo");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("hello world"));
    }

    void keepsLineHeightAcrossUndoAndPaste() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        auto *quickDocument = qobject_cast<QQuickTextDocument *>(
            editor->property("textDocument").value<QObject *>());
        QVERIFY(quickDocument);
        QTextDocument *document = quickDocument->textDocument();
        const auto allLinesSpaced = [document] {
            for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
                if (block.blockFormat().lineHeight() != 140)
                    return false;
            }
            return true;
        };

        // Undoing a deleted line leaves redo working.
        editor->setProperty("text", QStringLiteral("a\nb\nc"));
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 2), Q_ARG(int, 4));
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(editor->property("text").toString(), QStringLiteral("a\nc"));
        QMetaObject::invokeMethod(editor, "undo");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("a\nb\nc"));
        QVERIFY(document->isRedoAvailable());

        // Lines written over others keep the line height, however many there are.
        editor->setProperty("text", QStringLiteral("aa\nbb\ncc"));
        QGuiApplication::clipboard()->setText(QStringLiteral("X\nY"));
        QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 0), Q_ARG(int, 5));
        QMetaObject::invokeMethod(editor, "paste");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("X\nY\ncc"));
        QVERIFY(allLinesSpaced());
    }

    void opensFilesWithLineHeightAndNoUndo() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("notes.md"));
        const QByteArray contents("# Title\n\nSome **bold** text\n\n```\ncode\n```\n");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(contents), qint64(contents.size()));
        file.close();

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *editor = window->findChild<QQuickItem *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        QTextDocument *document = qobject_cast<QQuickTextDocument *>(
            editor->property("textDocument").value<QObject *>())->textDocument();

        // Typing first leaves something to undo, which opening must drop.
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        QTest::keyClick(window, Qt::Key_D);
        QVERIFY(document->isUndoAvailable());

        // One change for the whole load: styling the text in a second pass
        // over every block is what froze the window on long files.
        QSignalSpy changes(document, &QTextDocument::contentsChange);
        backend.open(QUrl::fromLocalFile(path));
        QCOMPARE(changes.count(), 1);
        QCOMPARE(editor->property("text").toString(), QString::fromUtf8(contents));
        QVERIFY(!document->isUndoAvailable());
        QCOMPARE(editor->property("cursorPosition").toInt(), 0);
        for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
            QCOMPARE(block.blockFormat().lineHeightType(), int(QTextBlockFormat::ProportionalHeight));
            QCOMPARE(block.blockFormat().lineHeight(), qreal(140));
        }
        QVERIFY(editor->flags().testFlag(QQuickItem::ItemObservesViewport));

        // A shorter file replaces all of the longer one.
        const QString shortPath = directory.filePath(QStringLiteral("short.md"));
        QFile shortFile(shortPath);
        QVERIFY(shortFile.open(QIODevice::WriteOnly));
        QCOMPARE(shortFile.write("Short\n"), qint64(6));
        shortFile.close();
        backend.open(QUrl::fromLocalFile(shortPath));
        QCOMPARE(editor->property("text").toString(), QStringLiteral("Short\n"));
        QCOMPARE(document->firstBlock().blockFormat().lineHeight(), qreal(140));
        QVERIFY(!document->isUndoAvailable());
    }

    void searchFollowsEditsWithoutTakingTheCaret() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *searchField = window->findChild<QObject *>(QStringLiteral("searchField"));
        QVERIFY(editor);
        QVERIFY(searchField);

        editor->setProperty("text", QStringLiteral("foo bar foo"));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        searchField->setProperty("text", QStringLiteral("foo"));
        QMetaObject::invokeMethod(window, "flushSearch");
        QCOMPARE(editor->property("selectedText").toString(), QStringLiteral("foo"));

        // Back in the text, typing goes where the caret is.
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        editor->setProperty("cursorPosition", 7);
        QTest::keyClick(window, 'x');
        QTest::keyClick(window, 'y');
        QCOMPARE(editor->property("text").toString(), QStringLiteral("foo barxy foo"));
        QCOMPARE(window->property("searchMatches").toList().size(), 2);

        // The current match's highlight leaves its old block even when text
        // above it is deleted.
        auto *quickDocument = qobject_cast<QQuickTextDocument *>(
            editor->property("textDocument").value<QObject *>());
        QVERIFY(quickDocument);
        QTextDocument *document = quickDocument->textDocument();
        const auto matchBackground = [document](int blockNumber) {
            const QTextBlock block = document->findBlockByNumber(blockNumber);
            for (const QTextLayout::FormatRange &range : block.layout()->formats()) {
                if (range.start == 0 && range.format.hasProperty(QTextFormat::BackgroundBrush))
                    return range.format.background().color();
            }
            return QColor();
        };
        editor->setProperty("text", QStringLiteral("long text\nfoo\nfoo"));
        searchField->setProperty("text", QStringLiteral("x"));
        QMetaObject::invokeMethod(window, "flushSearch");
        searchField->setProperty("text", QStringLiteral("foo"));
        QMetaObject::invokeMethod(window, "flushSearch");
        QMetaObject::invokeMethod(window, "moveSearch", Q_ARG(QVariant, 1));
        const QColor current = matchBackground(2);
        const QColor other = matchBackground(1);
        QVERIFY(current.isValid() && other.isValid() && current != other);
        QMetaObject::invokeMethod(editor, "remove", Q_ARG(int, 0), Q_ARG(int, 10));
        QCOMPARE(window->property("searchMatches").toList().size(), 2);
        QCOMPARE(window->property("searchMatchIndex").toInt(), 0);
        QCOMPARE(matchBackground(0), current);
        QCOMPARE(matchBackground(1), other);

        // Nor does it stay behind when another match moves into its offset.
        editor->setProperty("text", QStringLiteral("foo\nab\nfoo"));
        QMetaObject::invokeMethod(window, "moveSearch", Q_ARG(QVariant, 1));
        QCOMPARE(matchBackground(2), current);
        QMetaObject::invokeMethod(editor, "insert", Q_ARG(int, 0), Q_ARG(QString, QStringLiteral("abcdefg")));
        QCOMPARE(window->property("searchMatches").toList().first().toInt(), 7);
        QCOMPARE(matchBackground(2), other);

        // Matches are found where the highlighter finds them, even past a
        // character whose lowercase is longer.
        editor->setProperty("text", QString::fromUtf8("\xC4\xB0 ab"));
        searchField->setProperty("text", QStringLiteral("ab"));
        QMetaObject::invokeMethod(window, "flushSearch");
        QCOMPARE(editor->property("selectedText").toString(), QStringLiteral("ab"));
    }

    void replacesOneMatchAfterAnother() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *searchField = window->findChild<QObject *>(QStringLiteral("searchField"));
        QObject *replaceField = window->findChild<QObject *>(QStringLiteral("replaceField"));
        QObject *replaceButton = window->findChild<QObject *>(QStringLiteral("replaceButton"));
        QObject *replaceAllButton = window->findChild<QObject *>(QStringLiteral("replaceAllButton"));
        QVERIFY(editor && searchField && replaceField && replaceButton && replaceAllButton);

        editor->setProperty("text", QStringLiteral("foo foo foo"));
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        searchField->setProperty("text", QStringLiteral("foo"));
        replaceField->setProperty("text", QStringLiteral("Foo"));

        // A replacement the query still matches is not found again.
        QMetaObject::invokeMethod(replaceButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("Foo foo foo"));
        QMetaObject::invokeMethod(replaceButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("Foo Foo foo"));
        QMetaObject::invokeMethod(replaceButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("Foo Foo Foo"));

        // Replace All is one edit, so one undo takes it back.
        editor->setProperty("text", QStringLiteral("a foo b foo c"));
        replaceField->setProperty("text", QStringLiteral("x"));
        QMetaObject::invokeMethod(replaceAllButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("a x b x c"));
        QMetaObject::invokeMethod(editor, "undo");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("a foo b foo c"));

        // The text between the matches is written back as it was, its
        // non-breaking spaces too.
        editor->setProperty("text", QStringLiteral("foo a\u00a0b foo"));
        QMetaObject::invokeMethod(replaceAllButton, "clicked");
        QCOMPARE(backend.documentText(), QStringLiteral("x a\u00a0b x"));

        // Replace All normalizes CRLF in the replacement, handles multiple
        // blocks and diacritic-insensitive matches, and undoes in one step.
        editor->setProperty("text", QStringLiteral("Țară\nmiddle\ntara"));
        searchField->setProperty("text", QStringLiteral("tara"));
        replaceField->setProperty("text", QStringLiteral("line1\r\nline2"));
        QMetaObject::invokeMethod(replaceAllButton, "clicked");
        QCOMPARE(editor->property("text").toString(),
                 QStringLiteral("line1\nline2\nmiddle\nline1\nline2"));
        QMetaObject::invokeMethod(editor, "undo");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("Țară\nmiddle\ntara"));

        // Advancing past a replacement uses its normalized length, so a match
        // immediately after a CRLF replacement is not skipped.
        editor->setProperty("text", QStringLiteral("foofoo"));
        searchField->setProperty("text", QStringLiteral("foo"));
        replaceField->setProperty("text", QStringLiteral("a\r\nb"));
        QMetaObject::invokeMethod(replaceButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("a\nbfoo"));
        QCOMPARE(window->property("searchMatchIndex").toInt(), 0);
        QCOMPARE(editor->property("selectedText").toString(), QStringLiteral("foo"));
    }

    void refreshesSearchMatchesWhenOpeningAFile() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString firstPath = directory.filePath(QStringLiteral("first.md"));
        const QString secondPath = directory.filePath(QStringLiteral("second.md"));
        const QString emptyMatchPath = directory.filePath(QStringLiteral("none.md"));
        writeFile(firstPath, "foo bar foo");
        writeFile(secondPath, "012345 foo end");
        writeFile(emptyMatchPath, "nothing matches here");

        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *searchField = window->findChild<QObject *>(QStringLiteral("searchField"));
        QObject *replaceField = window->findChild<QObject *>(QStringLiteral("replaceField"));
        QObject *replaceAllButton = window->findChild<QObject *>(QStringLiteral("replaceAllButton"));
        QVERIFY(editor && searchField && replaceField && replaceAllButton);

        backend.open(QUrl::fromLocalFile(firstPath));
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        searchField->setProperty("text", QStringLiteral("foo"));
        QMetaObject::invokeMethod(window, "flushSearch");
        QCOMPARE(window->property("searchMatches").toList(), QVariantList({0, 8}));

        // Opening another file while Find & Replace is open must refresh the
        // match offsets instead of acting on the previous file's positions.
        backend.open(QUrl::fromLocalFile(secondPath));
        QCOMPARE(window->property("searchMatches").toList(), QVariantList({7}));
        QCOMPARE(window->property("searchMatchIndex").toInt(), 0);
        replaceField->setProperty("text", QStringLiteral("baz"));
        QMetaObject::invokeMethod(replaceAllButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("012345 baz end"));

        // A file with no matches clears the stale match list and index.
        backend.open(QUrl::fromLocalFile(emptyMatchPath));
        QVERIFY(window->property("searchMatches").toList().isEmpty());
        QCOMPARE(window->property("searchMatchIndex").toInt(), -1);

        // Opening a file whose match happens to sit at the previous file's
        // current-match offset does not leave that block painted as current.
        const QString offsetA = directory.filePath(QStringLiteral("offset-a.md"));
        const QString offsetB = directory.filePath(QStringLiteral("offset-b.md"));
        writeFile(offsetA, "0123456789\nfoo");
        writeFile(offsetB, "foo\n012345\nfoo\nbar");
        backend.open(QUrl::fromLocalFile(offsetA));
        QCOMPARE(window->property("searchMatches").toList(), QVariantList({11}));
        backend.open(QUrl::fromLocalFile(offsetB));
        QCOMPARE(window->property("searchMatches").toList(), QVariantList({0, 11}));
        QCOMPARE(window->property("searchMatchIndex").toInt(), 0);
        auto *quickDocument = qobject_cast<QQuickTextDocument *>(
            editor->property("textDocument").value<QObject *>());
        QVERIFY(quickDocument);
        QTextDocument *document = quickDocument->textDocument();
        const auto matchBackground = [document](int blockNumber) {
            const QTextBlock block = document->findBlockByNumber(blockNumber);
            for (const QTextLayout::FormatRange &range : block.layout()->formats()) {
                if (range.start == 0 && range.format.hasProperty(QTextFormat::BackgroundBrush))
                    return range.format.background().color();
            }
            return QColor();
        };
        QVERIFY(matchBackground(0).isValid());
        QVERIFY(matchBackground(2).isValid());
        QVERIFY(matchBackground(0) != matchBackground(2));
    }

    void handlesDetachedDocumentInHighlighter() {
        QTextDocument document;
        LatexHighlighter highlighter(&document);
        highlighter.setDocument(nullptr);
        highlighter.setSearch(QStringLiteral("test"), 0);
    }

    void countsWordsAfterEditsWithoutBlocking() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);

        editor->setProperty("text", QStringLiteral("one two"));
        QTRY_COMPARE(backend.wordCount(), 2);

        // Hold the thread pool's only thread so a count stays in flight until
        // the gate opens, whatever the timing.
        QThreadPool *pool = QThreadPool::globalInstance();
        const int maxThreads = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore gate;
        QSemaphore held;
        auto hold = [&] {
            pool->start([&] {
                held.release();
                gate.acquire();
            });
            held.acquire();
        };
        const auto restore = qScopeGuard([&] {
            gate.release(2);
            pool->waitForDone();
            pool->setMaxThreadCount(maxThreads);
        });
        auto &counting = backend.m_wordCountWatcher;
        QSignalSpy counted(&counting, &QFutureWatcher<int>::finished);

        // An edit made while a count runs gets one more count after it.
        hold();
        QMetaObject::invokeMethod(editor, "insert", Q_ARG(int, 7), Q_ARG(QString, QStringLiteral(" three")));
        QTRY_VERIFY(counting.isRunning());
        QMetaObject::invokeMethod(editor, "insert", Q_ARG(int, 13), Q_ARG(QString, QStringLiteral(" four")));
        QTRY_VERIFY(!backend.m_wordCountTimer.isActive());
        QCOMPARE(backend.wordCount(), 2);
        gate.release();
        QTRY_COMPARE(counted.count(), 2);
        QCOMPARE(backend.wordCount(), 4);

        // A file loaded while a count runs keeps its own count, and the
        // outdated one is dropped when it finishes.
        hold();
        QMetaObject::invokeMethod(editor, "insert", Q_ARG(int, 18), Q_ARG(QString, QStringLiteral(" five")));
        QTRY_VERIFY(counting.isRunning());
        backend.loadDocumentText(QStringLiteral("alpha"));
        QCOMPARE(backend.wordCount(), 1);
        gate.release();
        QTRY_COMPARE(counted.count(), 3);
        QCOMPARE(backend.wordCount(), 1);
        QVERIFY(!counting.isRunning());
        QVERIFY(!backend.m_wordCountTimer.isActive());
    }

    void searchWaitsForTypingToPause() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *searchField = window->findChild<QObject *>(QStringLiteral("searchField"));
        QObject *replaceField = window->findChild<QObject *>(QStringLiteral("replaceField"));
        QObject *replaceAllButton = window->findChild<QObject *>(QStringLiteral("replaceAllButton"));
        QVERIFY(editor && searchField && replaceField && replaceAllButton);

        // Typing does not search until it pauses.
        editor->setProperty("text", QStringLiteral("foo bar foo"));
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        searchField->setProperty("text", QStringLiteral("f"));
        searchField->setProperty("text", QStringLiteral("fo"));
        QCOMPARE(window->property("searchMatches").toList().size(), 0);
        QTRY_COMPARE(window->property("searchMatches").toList().size(), 2);
        QCOMPARE(editor->property("selectedText").toString(), QStringLiteral("fo"));

        // Return before the pause lands on the new query's first match.
        searchField->setProperty("text", QStringLiteral("bar"));
        QMetaObject::invokeMethod(window, "moveSearch", Q_ARG(QVariant, 1));
        QCOMPARE(window->property("searchMatchIndex").toInt(), 0);
        QCOMPARE(editor->property("selectedText").toString(), QStringLiteral("bar"));

        // Replace All before the pause replaces the new query's matches.
        searchField->setProperty("text", QStringLiteral("foo"));
        replaceField->setProperty("text", QStringLiteral("x"));
        QMetaObject::invokeMethod(replaceAllButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("x bar x"));

        // Closing the bar drops a search still waiting for the pause.
        searchField->setProperty("text", QStringLiteral("bar"));
        QMetaObject::invokeMethod(window, "closeSearch");
        QTest::qWait(300);
        QCOMPARE(editor->property("selectedText").toString(), QString());
    }

    void reopeningTheFindBarSearchesForWhatItHolds() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *searchField = window->findChild<QObject *>(QStringLiteral("searchField"));
        QObject *replaceField = window->findChild<QObject *>(QStringLiteral("replaceField"));
        QObject *replaceAllButton = window->findChild<QObject *>(QStringLiteral("replaceAllButton"));
        QVERIFY(editor && searchField && replaceField && replaceAllButton);

        editor->setProperty("text", QStringLiteral("foo bar foo"));
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        searchField->setProperty("text", QStringLiteral("foo"));
        QTRY_COMPARE(window->property("searchMatches").toList().size(), 2);

        // A query changed just before closing the bar is searched on reopening,
        // so Replace All does not cut at the old query's matches.
        searchField->setProperty("text", QStringLiteral("o"));
        QMetaObject::invokeMethod(window, "closeSearch");
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        replaceField->setProperty("text", QStringLiteral("x"));
        QMetaObject::invokeMethod(replaceAllButton, "clicked");
        QCOMPARE(editor->property("text").toString(), QStringLiteral("fxx bar fxx"));

        // Edits made while the bar was closed are searched on reopening too.
        QMetaObject::invokeMethod(window, "closeSearch");
        editor->setProperty("text", QStringLiteral("a bar"));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        searchField->setProperty("text", QStringLiteral("bar"));
        QTRY_COMPARE(window->property("searchMatches").toList().size(), 1);
        QMetaObject::invokeMethod(window, "closeSearch");
        editor->setProperty("text", QStringLiteral("bar bar bar"));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QCOMPARE(window->property("searchMatches").toList().size(), 3);
    }

    void reachesAndLeavesTheReplaceFieldFromTheKeyboard() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *replaceField = window->findChild<QObject *>(QStringLiteral("replaceField"));
        QVERIFY(editor && replaceField);

        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_Tab);
        QTRY_VERIFY(replaceField->property("activeFocus").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!window->property("searchOpen").toBool());

        // Escape closes the bar from the Replace field itself too.
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QMetaObject::invokeMethod(replaceField, "forceActiveFocus");
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!window->property("searchOpen").toBool());

        // A link inserted from the find bar puts the writer back in the text.
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QVERIFY(editor->property("activeFocus").toBool());
    }

    void keepsShortcutsBehindDialogs() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *dialog = window->findChild<QObject *>(QStringLiteral("unsavedChangesDialog"));
        QVERIFY(dialog);

        QMetaObject::invokeMethod(dialog, "open");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QVERIFY(!window->property("searchOpen").toBool());
        QMetaObject::invokeMethod(dialog, "close");
    }

    void togglesTheFontPickerFromItsButton() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto *button = window->findChild<QQuickItem *>(QStringLiteral("fontButton"));
        QObject *picker = window->findChild<QObject *>(QStringLiteral("fontPicker"));
        QVERIFY(button && picker);

        const QPoint center = button->mapToScene(
            QPointF(button->width() / 2, button->height() / 2)).toPoint();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_VERIFY(picker->property("opened").toBool());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center);
        QTRY_VERIFY(!picker->property("visible").toBool());
    }

    void showsLinkTooltipUrlAsPlainText() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *tooltipText =
            window->findChild<QObject *>(QStringLiteral("linkTooltipText"));
        QVERIFY(tooltipText);

        // A destination Qt would mistake for HTML must still read as itself.
        const QString destination =
            QStringLiteral("<img src=\"https://example.com/pixel\">");
        QVERIFY(Qt::mightBeRichText(destination));
        tooltipText->setProperty("text", destination);
        QCOMPARE(tooltipText->property("text").toString(), destination);
        QCOMPARE(tooltipText->property("textFormat").toInt(), int(Qt::PlainText));
    }

    void takesTheCodePanelFromTheTheme() {
        QTemporaryDir homeDirectory;
        QVERIFY(homeDirectory.isValid());

        const QByteArray originalHome = qgetenv("HOME");
        struct HomeRestorer {
            QByteArray value;
            ~HomeRestorer() { qputenv("HOME", value); }
        } restoreHome{originalHome};
        QVERIFY(qputenv("HOME", homeDirectory.path().toUtf8()));

        const QString themeDirectory = homeDirectory.path()
            + QStringLiteral("/.local/state/omarchy/current/theme");
        QVERIFY(QDir().mkpath(themeDirectory));

        Backend backend;
        const auto codePanelFor = [&themeDirectory, &backend](const QByteArray &palette) {
            QFile colorsFile(themeDirectory + QStringLiteral("/colors.toml"));
            if (!colorsFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
                return QColor();
            colorsFile.write(palette);
            colorsFile.close();
            // Reload the same backend so a missing key cannot inherit the
            // previous theme's panel color.
            backend.setDarkMode(!backend.darkMode());
            return QColor(backend.themePanelBackground());
        };

        // The shade the theme names for panels wins.
        QCOMPARE(codePanelFor("mode = \"dark\"\n"
                              "background = \"#111c18\"\n"
                              "foreground = \"#c1c497\"\n"
                              "lighter_background = \"#23372b\"\n"),
                 QColor(QStringLiteral("#23372b")));

        // Themes naming none leave code on a shade mixed from the page: a
        // little off the background, and nowhere near the text.
        const QColor mixedDark = codePanelFor("mode = \"dark\"\n"
                                              "background = \"#000000\"\n"
                                              "foreground = \"#ffffff\"\n");
        QVERIFY(mixedDark != QColor(Qt::black));
        QVERIFY(mixedDark.lightness() < 60);

        const QColor mixedLight = codePanelFor("mode = \"light\"\n"
                                               "background = \"#ffffff\"\n"
                                               "foreground = \"#000000\"\n");
        QVERIFY(mixedLight != QColor(Qt::white));
        QVERIFY(mixedLight.lightness() > 195);

        QCOMPARE(codePanelFor("mode = \"light\"\n"
                              "background = \"#ffffff\"\n"
                              "foreground = \"#000000\"\n"
                              "lighter_background = \"garbage\"\n"), mixedLight);

        // A theme whose lighter background is the page itself would leave code
        // with no panel at all, so it falls back to the mix as well.
        QVERIFY(codePanelFor("mode = \"dark\"\n"
                             "background = \"#0c0b0c\"\n"
                             "foreground = \"#fafcfb\"\n"
                             "lighter_background = \"#0c0b0c\"\n")
                != QColor(QStringLiteral("#0c0b0c")));
    }

    // Markers nested inside other markup stay hidden, as the caret skips them.
    void reportsThemeChangesOnlyWhenTheyHappen() {
        ScopedTheme theme("mode = \"dark\"\nbackground = \"#111111\"\n");
        QVERIFY(theme.ok);
        Backend backend;
        QSignalSpy colorsSpy(&backend, &Backend::themeColorsChanged);
        QSignalSpy modeSpy(&backend, &Backend::darkModeChanged);

        // The theme names its mode, so the desktop's setting changes nothing.
        backend.setDarkMode(false);
        QVERIFY(backend.darkMode());
        QCOMPARE(colorsSpy.count(), 0);
        QCOMPARE(modeSpy.count(), 0);
    }

    // A code span makes its own contents literal; it does not stop markup that
    // merely encloses one. Only a delimiter landing inside the code span does.
    // Emphasis may enclose a code span, so the code pass has to run last for the
    // code span to keep its own styling.
    // A stray asterisk next to whitespace is not an emphasis delimiter, so it
    // must not swallow a bullet or the operands of arithmetic.
    void labelsTheAccentInWhicheverReads() {
        // A light accent takes a dark label, a dark one a light label.
        QCOMPARE(Backend::readableOn(QStringLiteral("#FFD60A")), QStringLiteral("black"));
        QCOMPARE(Backend::readableOn(QStringLiteral("#7aa2f7")), QStringLiteral("black"));
        QCOMPARE(Backend::readableOn(QStringLiteral("#112233")), QStringLiteral("white"));
    }

    void loadsCurrentOmarchyTheme() {
        ScopedTheme theme(
            "mode = \"light\"\n"
            "accent = \"#112233\"\n"
            "selection = \"#445566\"\n"
            "selection_foreground = \"#fafafa\"\n"
            "background = \"#fefefe\"\n"
            "foreground = \"#101010\"\n");
        QVERIFY(theme.ok);

        Backend backend;
        QCOMPARE(backend.themeBackground(), QStringLiteral("#fefefe"));
        QCOMPARE(backend.themeForeground(), QStringLiteral("#101010"));
        QCOMPARE(backend.themeAccent(), QStringLiteral("#112233"));
        QCOMPARE(backend.themeSelection(), QStringLiteral("#445566"));
        QCOMPARE(backend.themeSelectionForeground(), QStringLiteral("#fafafa"));
        QVERIFY(!backend.darkMode());

        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        QCOMPARE(editor->property("selectionColor").value<QColor>(), QColor("#445566"));
        QCOMPARE(editor->property("selectedTextColor").value<QColor>(), QColor("#fafafa"));
    }

    void fallsBackForSelectionColors_data() {
        QTest::addColumn<QByteArray>("palette");
        QTest::addColumn<QString>("selection");
        QTest::addColumn<QString>("selectionForeground");

        QTest::newRow("bright_foreground")
            << QByteArray("foreground = \"#c0c0c0\"\n"
                          "bright_foreground = \"#ffffff\"\n"
                          "selection = \"#333333\"\n")
            << QStringLiteral("#333333") << QStringLiteral("#ffffff");
        QTest::newRow("foreground")
            << QByteArray("foreground = \"#c0c0c0\"\n"
                          "selection = \"#333333\"\n")
            << QStringLiteral("#333333") << QStringLiteral("#c0c0c0");
        QTest::newRow("selection_background")
            << QByteArray("foreground = \"#c0c0c0\"\n"
                          "selection_background = \"#222222\"\n")
            << QStringLiteral("#222222") << QStringLiteral("#c0c0c0");
    }

    void fallsBackForSelectionColors() {
        QFETCH(QByteArray, palette);
        QFETCH(QString, selection);
        QFETCH(QString, selectionForeground);

        QTemporaryDir homeDirectory;
        QVERIFY(homeDirectory.isValid());

        const QByteArray originalHome = qgetenv("HOME");
        struct HomeRestorer {
            QByteArray value;
            ~HomeRestorer() { qputenv("HOME", value); }
        } restoreHome{originalHome};
        QVERIFY(qputenv("HOME", homeDirectory.path().toUtf8()));

        const QString themeDirectory = homeDirectory.path()
            + QStringLiteral("/.local/state/omarchy/current/theme");
        QVERIFY(QDir().mkpath(themeDirectory));

        QFile colorsFile(themeDirectory + QStringLiteral("/colors.toml"));
        QVERIFY(colorsFile.open(QIODevice::WriteOnly | QIODevice::Text));
        QCOMPARE(colorsFile.write(palette), qint64(palette.size()));
        colorsFile.close();

        Backend backend;
        QCOMPARE(backend.themeSelection(), selection);
        QCOMPARE(backend.themeSelectionForeground(), selectionForeground);
    }

    void readsTomlValuesPastInlineComments() {
        // Every colour in every theme is a quoted "#rrggbb": the hash inside the quotes stays.
        QCOMPARE(Backend::tomlValue(QStringLiteral(" \"#1a1b26\" ")), QStringLiteral("#1a1b26"));
        QCOMPARE(Backend::tomlValue(QStringLiteral("\"#EDE6D6\"   # unbleached cloth")),
                 QStringLiteral("#EDE6D6"));
        QCOMPARE(Backend::tomlValue(QStringLiteral("'#445566'# no space before the hash")),
                 QStringLiteral("#445566"));
        QCOMPARE(Backend::tomlValue(QStringLiteral("\"rebecca#purple\"")),
                 QStringLiteral("rebecca#purple"));
        QCOMPARE(Backend::tomlValue(QStringLiteral(" #1a1b26 ")), QStringLiteral("#1a1b26"));
        QCOMPARE(Backend::tomlValue(QStringLiteral("\"#1a1b26")), QStringLiteral("\"#1a1b26"));
        QCOMPARE(Backend::tomlValue(QStringLiteral("\"\"")), QString());
        QCOMPARE(Backend::tomlValue(QString()), QString());
    }

    void keepsDefaultsForColorsItCannotParse() {
        ScopedTheme theme(
            "mode = \"dark\"          # warmed ink\r\n"
            "accent = \"#112233\"     # shell-white pigment\r\n"
            "selection = '#445566'\r\n"
            "background = \"#1a1b17\" # ink, warmed\r\n"
            "foreground = \"unbleached cloth\"\r\n");
        QVERIFY(theme.ok);

        Backend backend;
        QCOMPARE(backend.themeBackground(), QStringLiteral("#1a1b17"));
        QCOMPARE(backend.themeAccent(), QStringLiteral("#112233"));
        QCOMPARE(backend.themeSelection(), QStringLiteral("#445566"));
        QCOMPARE(backend.themeForeground(), QStringLiteral("#eeeeee"));
        QVERIFY(backend.darkMode());
    }

    void takesItsDefaultsFromTheModeTheThemeAsksFor() {
        ScopedTheme theme(
            "mode = \"light\"\n"
            "background = \"#ffffff\"\n"
            "foreground = \"unbleached cloth\"\n");
        QVERIFY(theme.ok);

        Backend backend;
        QVERIFY(!backend.darkMode());
        QCOMPARE(backend.themeForeground(), QStringLiteral("#222324"));
    }

    void ignoresFileWatcherEventsForSavedContents() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const QString path = directory.filePath(QStringLiteral("first-save.md"));
        Backend backend;
        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);

        backend.saveAs(QUrl::fromLocalFile(path));
        QVERIFY(QFileInfo::exists(path));

        QFile sameContents(path);
        QVERIFY(sameContents.open(QIODevice::WriteOnly | QIODevice::Truncate));
        sameContents.close();
        QTest::qWait(100);
        QCOMPARE(externalChangeSpy.count(), 0);

        QFile changedContents(path);
        QVERIFY(changedContents.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(changedContents.write("changed elsewhere"), qint64(17));
        changedContents.close();
        QTRY_COMPARE(externalChangeSpy.count(), 1);
    }

    void keepsCursorAndSelectionStableAcrossInsertions() {
        const QString mutationsPath = QFINDTESTDATA("../src/EditorMutations.js");
        QVERIFY(!mutationsPath.isEmpty());

        QQmlEngine engine;
        QQmlComponent component(&engine);
        const QByteArray harness = R"QML(
            import QtQuick
            import "EditorMutations.js" as EditorMutations

            TextEdit {
                function replaceText(start, end, replacement) {
                    remove(start, end);
                    insert(start, replacement);
                }

                property string insertionText
                property int insertionCursor
                property string wrappedText
                property int wrappedSelectionStart
                property int wrappedSelectionEnd

                Component.onCompleted: {
                    text = "alpha omega";
                    cursorPosition = 5;
                    EditorMutations.replaceRange(this, 5, 5, "one\r\ntwo");
                    insertionText = text;
                    insertionCursor = cursorPosition;

                    text = "alpha beta omega";
                    select(6, 10);
                    EditorMutations.replaceRange(this, selectionStart, selectionEnd,
                                                 "**beta**", 2, 6);
                    wrappedText = text;
                    wrappedSelectionStart = selectionStart;
                    wrappedSelectionEnd = selectionEnd;
                }
            }
        )QML";
        const QUrl harnessUrl = QUrl::fromLocalFile(
            QFileInfo(mutationsPath).absolutePath() + QStringLiteral("/MutationHarness.qml"));
        component.setData(harness, harnessUrl);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> editor(component.create());
        QVERIFY2(editor, qPrintable(component.errorString()));

        QCOMPARE(editor->property("insertionText").toString(),
                 QStringLiteral("alphaone\ntwo omega"));
        QCOMPARE(editor->property("insertionCursor").toInt(), 12);
        QCOMPARE(editor->property("wrappedText").toString(),
                 QStringLiteral("alpha **beta** omega"));
        QCOMPARE(editor->property("wrappedSelectionStart").toInt(), 8);
        QCOMPARE(editor->property("wrappedSelectionEnd").toInt(), 12);
    }

    void arrowKeysStepOverWholeCharacters() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);

        editor->setProperty("text", QStringLiteral("a😀b"));
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        editor->setProperty("cursorPosition", 1);
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(editor->property("cursorPosition").toInt(), 3);
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(editor->property("cursorPosition").toInt(), 1);
    }

    void characterKeysFollowThePlatformTheme() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);

        // Qt has no public way to change standard keys, so the test swaps
        // the platform theme that Qt asks for them.
        QPlatformTheme *originalTheme = QGuiApplicationPrivate::platform_theme;
        QVERIFY(originalTheme);
        SwappedCharacterKeysTheme swappedTheme(originalTheme);
        QGuiApplicationPrivate::platform_theme = &swappedTheme;
        const auto restoreTheme = qScopeGuard(
            [originalTheme] { QGuiApplicationPrivate::platform_theme = originalTheme; });

        editor->setProperty("text", QStringLiteral("a😀b"));
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        editor->setProperty("cursorPosition", 1);
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(editor->property("cursorPosition").toInt(), 3);
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(editor->property("cursorPosition").toInt(), 1);
    }

    void stepsOverWholeCharactersWhenTypingAndSaving() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);

        const auto setText = [&](const QString &value) {
            editor->setProperty("text", value);
            editor->setProperty("cursorPosition", 0);
        };
        const auto move = [&](int direction) -> int {
            const bool invoked = QMetaObject::invokeMethod(
                editor, "moveCursorVisibly", Q_ARG(QVariant, direction));
            return invoked ? editor->property("cursorPosition").toInt() : -1;
        };

        // Right steps over the whole emoji, so typing keeps it in the file.
        setText(QStringLiteral("a😀b"));
        editor->setProperty("cursorPosition", 1);
        QCOMPARE(move(1), 3);
        QVERIFY(QMetaObject::invokeMethod(editor, "insert", Q_ARG(int, 3),
                                          Q_ARG(QString, QStringLiteral("x"))));
        QCOMPARE(editor->property("text").toString(), QStringLiteral("a😀xb"));

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString savedPath = directory.filePath(QStringLiteral("emoji.md"));
        backend.saveAs(QUrl::fromLocalFile(savedPath));
        QFile saved(savedPath);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(saved.readAll()), QStringLiteral("a😀xb"));

        // Left steps back over the same cluster.
        setText(QStringLiteral("a😀b"));
        editor->setProperty("cursorPosition", 3);
        QCOMPARE(move(-1), 1);

        // Markers show at the caret, so it steps through them like any text.
        setText(QStringLiteral("**bold**"));
        editor->setProperty("cursorPosition", 0);
        QCOMPARE(move(1), 1);
        editor->setProperty("cursorPosition", 8);
        QCOMPARE(move(-1), 7);

        // Markers next to an emoji still step over the whole emoji.
        setText(QStringLiteral("*😀*x"));
        editor->setProperty("cursorPosition", 0);
        QCOMPARE(move(1), 1);
        QCOMPARE(move(1), 3);
        QCOMPARE(move(1), 4);

        // Paragraph separators still move one position at a time.
        setText(QStringLiteral("ab\ncd"));
        editor->setProperty("cursorPosition", 2);
        QCOMPARE(move(1), 3);
        QCOMPARE(move(-1), 2);
    }

    void stepsCursorByWholeGraphemeClusters() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);

        const auto step = [&](const QString &text, int from, int direction) {
            editor->setProperty("text", text);
            return backend.cursorPositionStep(from, direction);
        };

        // Qt 6 treats surrogate pairs, skin tone modifiers, ZWJ sequences,
        // regional indicators and combining marks as single cursor steps.
        QCOMPARE(step(QStringLiteral("a😀b"), 1, 1), 3);
        QCOMPARE(step(QStringLiteral("a😀b"), 3, -1), 1);
        QCOMPARE(step(QStringLiteral("a👍🏽b"), 1, 1), 5);
        QCOMPARE(step(QStringLiteral("a👍🏽b"), 5, -1), 1);
        QCOMPARE(step(QStringLiteral("a👨‍👩‍👧b"), 1, 1), 9);
        QCOMPARE(step(QStringLiteral("a👨‍👩‍👧b"), 9, -1), 1);
        QCOMPARE(step(QStringLiteral("a🇺🇸b"), 1, 1), 5);
        QCOMPARE(step(QStringLiteral("a1\u20e3b"), 1, 1), 3);
        QCOMPARE(step(QStringLiteral("ae\u0301b"), 1, 1), 3);

        // Document limits and paragraph separators are handled explicitly.
        QCOMPARE(step(QStringLiteral("a😀b"), 0, -1), 0);
        QCOMPARE(step(QStringLiteral("a😀b"), 4, 1), 4);
        QCOMPARE(step(QStringLiteral("ab\ncd"), 2, 1), 3);
        QCOMPARE(step(QStringLiteral("ab\ncd"), 3, -1), 2);
        QCOMPARE(step(QStringLiteral("ab\ncd"), 5, 1), 5);
        QCOMPARE(step(QStringLiteral("😀\nb"), 2, 1), 3);
        QCOMPARE(step(QStringLiteral("😀\nb"), 3, -1), 2);
    }

    void savesAndOpensFromFooterButtons() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QVERIFY(window->findChild<QObject *>(QStringLiteral("sourceEditor")));
        QVERIFY(!window->findChild<QObject *>(QStringLiteral("renderedPreview")));
        QVERIFY(!window->findChild<QObject *>(QStringLiteral("modeToggle")));

        QObject *saveButton = window->findChild<QObject *>(QStringLiteral("saveButton"));
        QObject *openButton = window->findChild<QObject *>(QStringLiteral("openButton"));
        QVERIFY(saveButton);
        QVERIFY(openButton);

        QSignalSpy saveDialogSpy(&backend, &Backend::saveDialogRequested);
        QVERIFY(QMetaObject::invokeMethod(saveButton, "clicked"));
        QCOMPARE(saveDialogSpy.count(), 1);

        QSignalSpy openDialogSpy(&backend, &Backend::openDialogRequested);
        QVERIFY(QMetaObject::invokeMethod(openButton, "clicked"));
        QCOMPARE(openDialogSpy.count(), 1);
    }

    void portalFilePickerOpensSavesAndClosesOnDestroy() {
        if (QStandardPaths::findExecutable(QStringLiteral("dbus-daemon")).isEmpty())
            QSKIP("needs dbus-daemon for a private bus");

        QProcess daemon;
        daemon.start(QStringLiteral("dbus-daemon"),
                     {QStringLiteral("--session"), QStringLiteral("--print-address"),
                      QStringLiteral("--nofork")});
        QVERIFY(daemon.waitForReadyRead(5000));
        const QString address = QString::fromUtf8(daemon.readLine()).trimmed();
        QDBusConnection serviceBus =
            QDBusConnection::connectToBus(address, QStringLiteral("omatex-portal-service"));
        QDBusConnection clientBus =
            QDBusConnection::connectToBus(address, QStringLiteral("omatex-portal-client"));
        const auto cleanup = qScopeGuard([&] {
            QDBusConnection::disconnectFromBus(QStringLiteral("omatex-portal-client"));
            QDBusConnection::disconnectFromBus(QStringLiteral("omatex-portal-service"));
            daemon.kill();
            daemon.waitForFinished();
        });
        QVERIFY(serviceBus.isConnected() && clientBus.isConnected());
        QVERIFY(serviceBus.registerService(QStringLiteral("org.freedesktop.portal.Desktop")));

        FakePortalRequest request;
        FakePortalChooser chooser(serviceBus, clientBus.baseService(), &request);
        QVERIFY(serviceBus.registerObject(QStringLiteral("/org/freedesktop/portal/desktop"),
                                          &chooser, QDBusConnection::ExportAllSlots));

        const QByteArray expectedHome = QDir::homePath().toUtf8() + '\0';
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString chosenOpen = dir.filePath(QStringLiteral("opened.md"));
        const QString chosenSave = dir.filePath(QStringLiteral("saved.md"));

        {
            PortalFilePicker picker(nullptr, clientBus);
            QSignalSpy openSpy(&picker, &PortalFilePicker::openSelected);
            QSignalSpy saveSpy(&picker, &PortalFilePicker::saveSelected);
            QSignalSpy cancelSpy(&picker, &PortalFilePicker::cancelled);
            QSignalSpy failSpy(&picker, &PortalFilePicker::failed);

            // Empty folder falls back to $HOME and passes modal/single/filters.
            picker.openFile(QString());
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("OpenFile"));
            QCOMPARE(chooser.lastTitle, QStringLiteral("Open File"));
            QCOMPARE(chooser.lastOptions.value(QStringLiteral("current_folder")).toByteArray(),
                     expectedHome);
            QCOMPARE(chooser.lastOptions.value(QStringLiteral("modal")).toBool(), true);
            QCOMPARE(chooser.lastOptions.value(QStringLiteral("multiple")).toBool(), false);
            QVERIFY(chooser.lastOptions.contains(QStringLiteral("filters")));
            QVERIFY(chooser.lastOptions.contains(QStringLiteral("current_filter")));
            chooser.respond(0, {{QStringLiteral("uris"),
                                 QStringList{QUrl::fromLocalFile(chosenOpen).toString()}}});
            QTRY_COMPARE(openSpy.count(), 1);
            QCOMPARE(openSpy.first().first().toUrl(), QUrl::fromLocalFile(chosenOpen));

            // Cancelling an open emits cancelled(false) without selecting a file.
            chooser.lastMethod.clear();
            picker.openFile(dir.path());
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("OpenFile"));
            QCOMPARE(chooser.lastOptions.value(QStringLiteral("current_folder")).toByteArray(),
                     dir.path().toUtf8() + '\0');
            chooser.respond(1);
            QTRY_COMPARE(cancelSpy.count(), 1);
            QCOMPARE(cancelSpy.last().first().toBool(), false);
            QCOMPARE(openSpy.count(), 1);

            // An empty URI list on success also counts as cancellation.
            chooser.lastMethod.clear();
            picker.openFile(dir.path());
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("OpenFile"));
            chooser.respond(0);
            QTRY_COMPARE(cancelSpy.count(), 2);
            QCOMPARE(cancelSpy.last().first().toBool(), false);

            // Save passes current_folder and current_name (with $HOME fallback for missing folders).
            chooser.lastMethod.clear();
            picker.saveFile(QUrl::fromLocalFile(dir.filePath(QStringLiteral("missing/draft.md"))));
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("SaveFile"));
            QCOMPARE(chooser.lastTitle, QStringLiteral("Save File"));
            QCOMPARE(chooser.lastOptions.value(QStringLiteral("current_folder")).toByteArray(),
                     expectedHome);
            QCOMPARE(chooser.lastOptions.value(QStringLiteral("current_name")).toString(),
                     QStringLiteral("draft.md"));
            chooser.respond(0, {{QStringLiteral("uris"),
                                 QStringList{QUrl::fromLocalFile(chosenSave).toString()}}});
            QTRY_COMPARE(saveSpy.count(), 1);
            QCOMPARE(saveSpy.first().first().toUrl(), QUrl::fromLocalFile(chosenSave));

            // Replacing a pending save with another save closes the old one without cancelling.
            chooser.lastMethod.clear();
            request.closed = false;
            picker.saveFile(QUrl::fromLocalFile(chosenSave));
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("SaveFile"));
            QCOMPARE(chooser.lastOptions.value(QStringLiteral("current_folder")).toByteArray(),
                     dir.path().toUtf8() + '\0');

            chooser.lastMethod.clear();
            picker.saveFile(QUrl::fromLocalFile(chosenSave));
            QCOMPARE(cancelSpy.count(), 2);
            QTRY_VERIFY(request.closed);
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("SaveFile"));

            // Replacing a pending save with an open closes it and emits cancelled(true).
            chooser.lastMethod.clear();
            request.closed = false;
            picker.openFile(dir.path());
            QCOMPARE(cancelSpy.count(), 3);
            QCOMPARE(cancelSpy.last().first().toBool(), true);
            QTRY_VERIFY(request.closed);
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("OpenFile"));
            chooser.respond(1);
            QTRY_COMPARE(cancelSpy.count(), 4);
            QCOMPARE(cancelSpy.last().first().toBool(), false);

            // Missing portal object emits failed(..., true) for a save without cancelled().
            serviceBus.unregisterObject(QStringLiteral("/org/freedesktop/portal/desktop"));
            picker.saveFile(QUrl::fromLocalFile(chosenSave));
            QTRY_COMPARE(failSpy.count(), 1);
            QCOMPARE(failSpy.last().at(0).toString(),
                     QStringLiteral("The desktop's file chooser (xdg-desktop-portal) is not available."));
            QCOMPARE(failSpy.last().at(1).toBool(), true);
            QCOMPARE(cancelSpy.count(), 4);

            // Re-register and leave a save request pending so destruction must close it.
            QVERIFY(serviceBus.registerObject(QStringLiteral("/org/freedesktop/portal/desktop"),
                                              &chooser, QDBusConnection::ExportAllSlots));
            chooser.lastMethod.clear();
            request.closed = false;
            picker.saveFile(QUrl::fromLocalFile(chosenSave));
            QTRY_COMPARE(chooser.lastMethod, QStringLiteral("SaveFile"));
        }
        QTRY_VERIFY(request.closed);
    }

    void wiresPortalFilePickerSignalsInMainWindow() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString openPath = dir.filePath(QStringLiteral("note.md"));
        const QString savePath = dir.filePath(QStringLiteral("out.md"));
        writeFile(openPath, "from portal");

        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        PortalFilePicker filePicker(nullptr, QDBusConnection(QStringLiteral("disconnected-test")));
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        engine.rootContext()->setContextProperty(QStringLiteral("filePicker"), &filePicker);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        // Selecting a file to open loads it and sets suggestedOpenDirectory.
        emit filePicker.openSelected(QUrl::fromLocalFile(openPath));
        QCOMPARE(backend.documentText(), QStringLiteral("from portal"));
        QCOMPARE(backend.suggestedOpenDirectory(), dir.path());

        // Selecting a file to save writes it.
        emit filePicker.saveSelected(QUrl::fromLocalFile(savePath));
        QCOMPARE(readFile(savePath), QByteArray("from portal"));

        // Cancelling or failing an open leaves pending save state untouched.
        window->setProperty("pendingAction", QStringLiteral("close"));
        window->setProperty("awaitingPendingSave", true);
        emit filePicker.cancelled(false);
        QCOMPARE(window->property("pendingAction").toString(), QStringLiteral("close"));
        QVERIFY(window->property("awaitingPendingSave").toBool());

        emit filePicker.failed(QStringLiteral("open failed"), false);
        QCOMPARE(window->property("pendingAction").toString(), QStringLiteral("close"));
        QVERIFY(window->property("awaitingPendingSave").toBool());
        QCOMPARE(backend.status(), QStringLiteral("open failed"));

        // Cancelling or failing a save clears pending close/open state and reports errors.
        emit filePicker.cancelled(true);
        QCOMPARE(window->property("pendingAction").toString(), QString());
        QVERIFY(!window->property("awaitingPendingSave").toBool());

        window->setProperty("pendingAction", QStringLiteral("close"));
        window->setProperty("awaitingPendingSave", true);
        emit filePicker.failed(QStringLiteral("portal unavailable"), true);
        QCOMPARE(window->property("pendingAction").toString(), QString());
        QVERIFY(!window->property("awaitingPendingSave").toBool());
        QCOMPARE(backend.status(), QStringLiteral("portal unavailable"));
    }

    void flashesScrollBarOnlyWhenPaging() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *linger = window->findChild<QObject *>(QStringLiteral("scrollLinger"));
        QVERIFY(editor);
        QVERIFY(linger);

        QStringList lines;
        for (int i = 0; i < 300; ++i)
            lines << QStringLiteral("line %1").arg(i);
        editor->setProperty("text", lines.join(QLatin1Char('\n')));
        QVERIFY(QMetaObject::invokeMethod(editor, "forceActiveFocus"));
        QTRY_VERIFY(editor->property("activeFocus").toBool());

        // Writing past the bottom edge scrolls along, but leaves the bar hidden.
        editor->setProperty("cursorPosition", editor->property("length").toInt());
        QVERIFY(!linger->property("running").toBool());

        QTest::keyClick(window, Qt::Key_PageUp);
        QVERIFY(linger->property("running").toBool());

        QMetaObject::invokeMethod(linger, "stop");
        QTest::keyClick(window, Qt::Key_Home, Qt::ControlModifier);
        QVERIFY(linger->property("running").toBool());
        QCOMPARE(editor->property("cursorPosition").toInt(), 0);
    }

    void fallsBackFromNonPositiveWindowGeometry() {
        QSettings settings;
        settings.setValue(QStringLiteral("window/width"), 0);
        settings.setValue(QStringLiteral("window/height"), -10);
        const auto cleanup = qScopeGuard([&settings] {
            settings.remove(QStringLiteral("window/width"));
            settings.remove(QStringLiteral("window/height"));
        });

        Backend backend;
        const QVariantMap geometry = backend.windowGeometry();
        QCOMPARE(geometry.value(QStringLiteral("width")).toInt(), 1280);
        QCOMPARE(geometry.value(QStringLiteral("height")).toInt(), 820);
    }

    void keepsWindowedGeometryWhenClosedFromFullscreen() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        QSettings settings;
        const auto cleanup = qScopeGuard([&settings] {
            settings.remove(QStringLiteral("window/x"));
            settings.remove(QStringLiteral("window/y"));
            settings.remove(QStringLiteral("window/width"));
            settings.remove(QStringLiteral("window/height"));
            settings.remove(QStringLiteral("window/maximized"));
        });

        Backend backend;
        backend.saveWindowGeometry(50, 60, 900, 650, false);

        {
            QQmlEngine engine;
            engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
            QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
            QVERIFY2(component.isReady(), qPrintable(component.errorString()));
            QScopedPointer<QObject> object(component.create());
            auto *window = qobject_cast<QQuickWindow *>(object.data());
            QVERIFY(window);
            window->setVisibility(QWindow::FullScreen);
            window->resize(1920, 1080);
            // Closing a window hides it before destruction; visibility is
            // Hidden by the time Component.onDestruction runs.
            window->hide();
            QCOMPARE(window->visibility(), QWindow::Hidden);
        }

        const QVariantMap saved = backend.windowGeometry();
        QCOMPARE(saved.value(QStringLiteral("width")).toInt(), 900);
        QCOMPARE(saved.value(QStringLiteral("height")).toInt(), 650);
        QCOMPARE(saved.value(QStringLiteral("maximized")).toBool(), false);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + QStringLiteral("/language"), dir.path());
        QCOMPARE(translator.language(), QStringLiteral("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        writeFile(dir.path() + QStringLiteral("/language"), "pt-BR\n");
        writeFile(dir.path() + QStringLiteral("/pt.json"), R"({"Save": "Guardar", "Open": "Abrir"})");
        writeFile(dir.path() + QStringLiteral("/pt-BR.json"), R"({"Save": "Salvar"})");

        Translator translator(dir.path() + QStringLiteral("/language"), dir.path());
        QCOMPARE(translator.language(), QStringLiteral("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QStringLiteral("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QStringLiteral("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        writeFile(dir.path() + QStringLiteral("/language"), "ru\n");
        writeFile(dir.path() + QStringLiteral("/en.json"), R"({"%n Words": {"one": "%n Word", "other": "%n Words"}})");
        writeFile(dir.path() + QStringLiteral("/ru.json"),
                  R"({"%n Words": {"one": "%n слово", "few": "%n слова", "many": "%n слов", "other": "%n слова"}})");

        Translator translator(dir.path() + QStringLiteral("/language"), dir.path());
        QCOMPARE(translator.translate("Main", "%n Words", nullptr, 21), QStringLiteral("%n слово"));
        QCOMPARE(translator.translate("Main", "%n Words", nullptr, 22), QStringLiteral("%n слова"));
        QCOMPARE(translator.translate("Main", "%n Words", nullptr, 25), QStringLiteral("%n слов"));
    }

    void translatorTakesEnglishPluralRulesForAnEnglishFallback() {
        // A counted string the catalog lacks shows its English forms, picked
        // by English rules: 21 is "one" in Russian, and 1 is "other" in Japanese.
        QTemporaryDir dir;
        writeFile(dir.path() + QStringLiteral("/en.json"), R"({"%n Words": {"one": "%n Word", "other": "%n Words"}})");
        writeFile(dir.path() + QStringLiteral("/ru.json"), R"({"Save": "Сохранить"})");
        writeFile(dir.path() + QStringLiteral("/ja.json"), R"({"Save": "保存"})");
        const auto restore = qScopeGuard([locale = QLocale(), direction = QGuiApplication::layoutDirection()] {
            QLocale::setDefault(locale);
            QGuiApplication::setLayoutDirection(direction);
        });

        writeFile(dir.path() + QStringLiteral("/language"), "ru\n");
        Translator russian(dir.path() + QStringLiteral("/language"), dir.path());
        QCOMPARE(russian.translate("Main", "%n Words", nullptr, 21), QStringLiteral("%n Words"));

        writeFile(dir.path() + QStringLiteral("/language"), "ja\n");
        Translator japanese(dir.path() + QStringLiteral("/language"), dir.path());
        QCOMPARE(japanese.translate("Main", "%n Words", nullptr, 1), QStringLiteral("%n Word"));
    }

    void translatorFollowsALanguageSwitch() {
        QTemporaryDir dir;
        const QString language = dir.path() + QStringLiteral("/language");
        // omarchy-language replaces the file, which drops it from a watch.
        const auto pick = [&](const QByteArray &code) {
            writeFile(dir.path() + QStringLiteral("/next"), code + "\n");
            QFile::remove(language);
            QVERIFY(QFile::rename(dir.path() + QStringLiteral("/next"), language));
        };
        pick("da");
        writeFile(dir.path() + QStringLiteral("/da.json"), R"({"Save": "Gem"})");
        writeFile(dir.path() + QStringLiteral("/ar.json"), R"({"Save": "حفظ"})");

        const auto restore = qScopeGuard([locale = QLocale(), direction = QGuiApplication::layoutDirection()] {
            QLocale::setDefault(locale);
            QGuiApplication::setLayoutDirection(direction);
        });
        Translator translator(language, dir.path());
        QCOMPARE(translator.translate("Main", "Save"), QStringLiteral("Gem"));

        pick("ar");
        QTRY_COMPARE(translator.language(), QStringLiteral("ar"));
        QCOMPARE(translator.translate("Main", "Save"), QStringLiteral("حفظ"));
        QCOMPARE(QGuiApplication::layoutDirection(), Qt::RightToLeft);

        pick("da");
        QTRY_COMPARE(translator.language(), QStringLiteral("da"));
        QCOMPARE(QGuiApplication::layoutDirection(), Qt::LeftToRight);
    }

    void englishCatalogMatchesTheSources() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when a count is passed, as its
        // English plural forms, and nothing else is.
        QStringList problems;
        const QMap<QString, bool> used = translatables(sourceFolder(), &problems);
        QVERIFY(used.value(QStringLiteral("%n Words")));
        const QJsonObject english = readCatalog(sourceFolder() + QStringLiteral("/i18n/en.json"), &problems);
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << QStringLiteral("missing from en.json: ") + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << QStringLiteral("counted, so needs its one and other forms: ") + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << QStringLiteral("should be itself: ") + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << QStringLiteral("in en.json but no source translates it: ") + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    void catalogsMatchTheEnglishOne() {
        const QStringList problems = catalogProblems(sourceFolder() + QStringLiteral("/i18n"));
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    void catalogChecksCatchBrokenTranslations() {
        QTemporaryDir dir;
        writeFile(dir.filePath(QStringLiteral("en.json")),
                  R"({"Open %1": "Open %1", "&Cancel": "&Cancel", "&Discard": "&Discard", "&Save": "&Save",
                      "%n Words": {"one": "%n Word", "other": "%n Words"}})");
        writeFile(dir.filePath(QStringLiteral("pl.json")),
                  R"({"Open %1": "Otwórz", "%n Words": {"one": "%n słowo", "few": "%n słowa", "other": "%n słowa"}})");
        writeFile(dir.filePath(QStringLiteral("da.json")),
                  R"({"Open %1": "Åbn %1", "&Cancel": "&Annuller", "&Discard": "&Afvis", "&Save": "Gem"})");
        writeFile(dir.filePath(QStringLiteral("xx.json")), "{}");
        QStringList problems = catalogProblems(dir.path());
        problems.sort();
        QCOMPARE(problems, QStringList({QStringLiteral("da: &Discard: shares its access key"),
                                        QStringLiteral("da: &Save: needs an access key"),
                                        QStringLiteral("pl: %n Words: needs exactly the plural forms few, many, one, other"),
                                        QStringLiteral("pl: Open %1: has other placeholders than the English"),
                                        QStringLiteral("xx.json: not one of Omarchy's language codes")}));
    }

    void everyCatalogIsCompiledIn() {
        QFile resources(sourceFolder() + QStringLiteral("/resources.qrc"));
        QVERIFY(resources.open(QIODevice::ReadOnly));
        const QString listed = QString::fromUtf8(resources.readAll());
        QStringList left;
        for (const QString &name : QDir(sourceFolder() + QStringLiteral("/i18n"))
                 .entryList({QStringLiteral("*.json")}, QDir::Files))
            if (!listed.contains(QStringLiteral("<file>i18n/") + name + QStringLiteral("</file>")))
                left << name;
        QVERIFY2(left.isEmpty(), qPrintable(QStringLiteral("not in resources.qrc: ") + left.join(QStringLiteral(", "))));
    }

    void dialogButtonsTakeTheirAccessKeysFromTheTranslation() {
        QTemporaryDir dir;
        writeFile(dir.path() + QStringLiteral("/language"), "da\n");
        writeFile(dir.path() + QStringLiteral("/da.json"),
                  R"json({"&Cancel": "&Annuller", "&Discard": "&Kassér", "&Save": "Gem (&G)"})json");
        Translator translator(dir.path() + QStringLiteral("/language"), dir.path());
        QCoreApplication::installTranslator(&translator);
        const auto removeTranslator = qScopeGuard([&translator] {
            QCoreApplication::removeTranslator(&translator);
        });

        const QString dialogQmlPath = QFINDTESTDATA("../src/UnsavedChangesDialog.qml");
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import QtQuick.Controls
            ApplicationWindow {
                width: 640
                height: 420
                visible: true
                UnsavedChangesDialog { objectName: "dialog"; containerWidth: 640; containerHeight: 420 }
            }
        )QML", QUrl::fromLocalFile(QFileInfo(dialogQmlPath).absolutePath() + QStringLiteral("/Harness.qml")));
        QScopedPointer<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.data());
        QObject *dialog = root->findChild<QObject *>(QStringLiteral("dialog"));
        QVERIFY(window && dialog);

        QSignalSpy cancelSpy(dialog, SIGNAL(cancelRequested()));
        QSignalSpy discardSpy(dialog, SIGNAL(discardRequested()));
        QSignalSpy saveSpy(dialog, SIGNAL(saveRequested()));
        const auto press = [&](Qt::Key key) {
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            QTest::keyClick(window, key, Qt::AltModifier);
        };

        // The English keys are the translation's now.
        press(Qt::Key_C);
        QCOMPARE(cancelSpy.count(), 0);
        QTest::keyClick(window, Qt::Key_A, Qt::AltModifier);
        QTRY_COMPARE(cancelSpy.count(), 1);
        press(Qt::Key_K);
        QTRY_COMPARE(discardSpy.count(), 1);
        press(Qt::Key_G);
        QTRY_COMPARE(saveSpy.count(), 1);

        // The label shows without its marker, the key underlined.
        QQuickItem *save = nullptr;
        for (QQuickItem *item : root->findChildren<QQuickItem *>())
            if (item->property("mnemonicLabel").toString() == QStringLiteral("Gem (&G)"))
                save = item;
        QVERIFY(save);
        QCOMPARE(save->property("text").toString(), QStringLiteral("Gem (G)"));
        QCOMPARE(save->property("formattedText").toString(), QStringLiteral("Gem (<u>G</u>)"));
    }

    void unsavedChangesDialogPicksWithABareLetterOrAlt() {
        const QString dialogQmlPath = QFINDTESTDATA("../src/UnsavedChangesDialog.qml");
        QVERIFY(!dialogQmlPath.isEmpty());

        QQmlEngine engine;
        engine.addImportPath(QFileInfo(dialogQmlPath).absolutePath());
        QQmlComponent component(&engine);
        const QByteArray harness = R"QML(
            import QtQuick
            import QtQuick.Controls

            ApplicationWindow {
                width: 640
                height: 420
                visible: true

                UnsavedChangesDialog {
                    id: dialog
                    objectName: "unsavedChangesDialog"
                    containerWidth: parent.width
                    containerHeight: parent.height
                }
            }
        )QML";
        component.setData(harness, QUrl::fromLocalFile(
            QFileInfo(dialogQmlPath).absolutePath() + QStringLiteral("/ShortcutHarness.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));

        auto *window = qobject_cast<QQuickWindow *>(root.data());
        QVERIFY(window);
        QObject *dialog = root->findChild<QObject *>(QStringLiteral("unsavedChangesDialog"));
        QVERIFY(dialog);

        QSignalSpy cancelSpy(dialog, SIGNAL(cancelRequested()));
        QSignalSpy discardSpy(dialog, SIGNAL(discardRequested()));
        QSignalSpy saveSpy(dialog, SIGNAL(saveRequested()));

        // There is nothing to type into, so the bare letter picks, and Alt
        // with it still does. A Ctrl chord is not the button's key.
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(cancelSpy.count(), 0);
        QVERIFY(dialog->property("opened").toBool());

        const auto pick = [&](Qt::Key key, Qt::KeyboardModifiers modifiers, QSignalSpy &spy) {
            const int before = spy.count();
            QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
            QTRY_VERIFY(dialog->property("opened").toBool());
            QTest::keyClick(window, key, modifiers);
            QTRY_COMPARE(spy.count(), before + 1);
            QVERIFY(!dialog->property("opened").toBool());
        };
        pick(Qt::Key_C, Qt::NoModifier, cancelSpy);
        pick(Qt::Key_D, Qt::NoModifier, discardSpy);
        pick(Qt::Key_S, Qt::NoModifier, saveSpy);
        pick(Qt::Key_C, Qt::AltModifier, cancelSpy);
        pick(Qt::Key_D, Qt::AltModifier, discardSpy);
        pick(Qt::Key_S, Qt::AltModifier, saveSpy);
        if (QTest::currentTestFailed())
            return;

        // With the dialog closed, the keys are inert.
        QTest::keyClick(window, Qt::Key_C);
        QTest::keyClick(window, Qt::Key_D);
        QTest::keyClick(window, Qt::Key_S);
        QTest::keyClick(window, Qt::Key_C, Qt::AltModifier);
        QTest::keyClick(window, Qt::Key_D, Qt::AltModifier);
        QTest::keyClick(window, Qt::Key_S, Qt::AltModifier);
        QCOMPARE(cancelSpy.count(), 2);
        QCOMPARE(discardSpy.count(), 2);
        QCOMPARE(saveSpy.count(), 2);
    }

    void unsavedChangesDialogTakesTheLetterFromTheEditor() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("notes.md"));
        writeFile(path, "on disk");

        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());
        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        // A run that fails before Discard must not leave "draft" for the
        // next run's editor to recover.
        const auto forgetDraft = qScopeGuard([&backend] { backend.discardRecovery(); });
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *dialog = window->findChild<QObject *>(QStringLiteral("unsavedChangesDialog"));
        QVERIFY(editor && dialog);
        QSignalSpy cancelSpy(dialog, SIGNAL(cancelRequested()));
        QSignalSpy discardSpy(dialog, SIGNAL(discardRequested()));

        // The writer is typing when the prompt comes up.
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        QTRY_VERIFY(editor->property("activeFocus").toBool());
        for (char c : QByteArrayLiteral("draft"))
            QTest::keyClick(window, c);
        QCOMPARE(editor->property("text").toString(), QStringLiteral("draft"));
        QTRY_VERIFY(backend.modified());
        QVERIFY(QMetaObject::invokeMethod(window, "requestOpen",
                                          Q_ARG(QVariant, QUrl::fromLocalFile(path))));
        QTRY_VERIFY(dialog->property("opened").toBool());

        // The letter goes to the dialog, never into the text behind it.
        QTest::keyClick(window, Qt::Key_C);
        QTRY_COMPARE(cancelSpy.count(), 1);
        QVERIFY(!dialog->property("opened").toBool());
        QCOMPARE(editor->property("text").toString(), QStringLiteral("draft"));
        QCOMPARE(window->property("pendingAction").toString(), QString());

        QVERIFY(QMetaObject::invokeMethod(window, "requestOpen",
                                          Q_ARG(QVariant, QUrl::fromLocalFile(path))));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_D);
        QTRY_COMPARE(discardSpy.count(), 1);
        QTRY_COMPARE(editor->property("text").toString(), QStringLiteral("on disk"));
    }

    void scalesTextWithDesktopTextSize() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        QCOMPARE(editor->property("font").value<QFont>().pixelSize(), 20);

        // `omarchy display text size 16` sets the GNOME factor to 16/12.
        backend.setDesktopTextScale(16.0 / 12.0);
        QCOMPARE(window->property("editorFontPixelSize").toInt(), 27);
        QCOMPARE(editor->property("font").value<QFont>().pixelSize(), 27);

        backend.setDesktopTextScale(9.0 / 12.0);
        QCOMPARE(window->property("editorFontPixelSize").toInt(), 15);
        QCOMPARE(editor->property("font").value<QFont>().pixelSize(), 15);
    }

    void stepsTextSizeOnTopOfTheDesktopScale() {
        Backend backend;
        QSignalSpy textScaleSpy(&backend, &Backend::textScaleChanged);
        backend.setDesktopTextScale(1.5);
        QCOMPARE(backend.textScale(), 1.5);

        backend.increaseTextSize();
        QCOMPARE(backend.textScale(), 1.5 * 1.1);
        backend.decreaseTextSize();
        backend.decreaseTextSize();
        QCOMPARE(backend.textScale(), 1.5 * 0.9);

        // The ends of the ladder hold instead of running away.
        for (int step = 0; step < 8; ++step)
            backend.decreaseTextSize();
        QCOMPARE(backend.textScale(), 1.5 * 0.5);
        const int settledCount = textScaleSpy.count();
        backend.decreaseTextSize();
        QCOMPARE(textScaleSpy.count(), settledCount);

        // A new window picks the size back up.
        Backend reopened;
        QCOMPARE(reopened.textScale(), 0.5);

        for (int step = 0; step < 20; ++step)
            backend.increaseTextSize();
        QCOMPARE(backend.textScale(), 1.5 * 3.0);
        QCOMPARE(Backend().textScale(), 3.0);
        const int maximumCount = textScaleSpy.count();
        backend.increaseTextSize();
        QCOMPARE(textScaleSpy.count(), maximumCount);

        backend.resetTextSize();
        QCOMPARE(backend.textScale(), 1.5);
        QCOMPARE(Backend().textScale(), 1.0);
    }

    void banksTouchpadScrollBeforeChangingTextSize() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *scroll = window->findChild<QObject *>(QStringLiteral("editorScroll"));
        QVERIFY(scroll);

        const auto scrollBy = [scroll](int angle, int pixels) {
            const QVariant wheel = QVariantMap{
                {QStringLiteral("angleDelta"), QVariantMap{{QStringLiteral("y"), angle}}},
                {QStringLiteral("pixelDelta"), QVariantMap{{QStringLiteral("y"), pixels}}}};
            QVERIFY(QMetaObject::invokeMethod(scroll, "zoomByWheel", Q_ARG(QVariant, wheel)));
        };

        // A touchpad trickles in pixels: a nudge is not a whole step yet. Its
        // events carry a synthesized angleDelta as well, as Wayland sends them.
        scrollBy(240, 20);
        scrollBy(240, 20);
        QCOMPARE(backend.textScale(), 1.0);
        scrollBy(240, 20);
        QCOMPARE(backend.textScale(), 1.1);

        // A wheel notch is one step, and reversing drops the banked remainder.
        scrollBy(-120, 0);
        QCOMPARE(backend.textScale(), 1.0);

        backend.resetTextSize();
    }

    void growsTextFromEitherPlusKey() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QQuickWindow *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        // Qt resolves a shifted = to Ctrl++ rather than to Ctrl+=, and a layout
        // that puts + on its own key never produces Ctrl+= at all.
        QTest::keyClick(window, Qt::Key_Plus, Qt::ControlModifier);
        QCOMPARE(backend.textScale(), 1.1);
        QTest::keyClick(window, Qt::Key_Equal, Qt::ControlModifier);
        QCOMPARE(backend.textScale(), 1.25);
        QTest::keyClick(window, Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(backend.textScale(), 1.1);

        // Exercise the actual reset binding as well as zooming out below 100%.
        QTest::keyClick(window, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(backend.textScale(), 1.0);
        QTest::keyClick(window, Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(backend.textScale(), 0.9);
        QTest::keyClick(window, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(backend.textScale(), 1.0);
    }

    void findsWhatToComplete() {
        const auto at = [](const QString &line) { return LatexProject::contextAt(line); };
        LatexProject::Context context = at(QStringLiteral("See \\ref{sec:in"));
        QCOMPARE(context.kind, QStringLiteral("label"));
        QCOMPARE(context.start, 9);
        QCOMPARE(context.query, QStringLiteral("sec:in"));
        // Only the key after the last comma, past its spaces.
        context = at(QStringLiteral("\\parencite[p.~3]{knuth, lam"));
        QCOMPARE(context.kind, QStringLiteral("citation"));
        QCOMPARE(context.query, QStringLiteral("lam"));
        QCOMPARE(context.start, 24);
        QCOMPARE(at(QStringLiteral("\\citep{")).query, QString());
        QCOMPARE(at(QStringLiteral("\\Cref{")).kind, QStringLiteral("label"));
        QCOMPARE(at(QStringLiteral("  \\begin{ite")).kind, QStringLiteral("environment"));
        QCOMPARE(at(QStringLiteral("\\input{chap/o")).query, QStringLiteral("chap/o"));
        QCOMPARE(at(QStringLiteral("\\includegraphics[width=3cm]{fig")).kind, QStringLiteral("graphic"));
        // Outside an argument it knows, past one, or in a comment: nothing.
        QVERIFY(at(QStringLiteral("\\textbf{bo")).kind.isEmpty());
        QVERIFY(at(QStringLiteral("\\ref{a} and")).kind.isEmpty());
        QVERIFY(at(QStringLiteral("% \\ref{a")).kind.isEmpty());
        QCOMPARE(at(QStringLiteral("50\\% of \\ref{a")).kind, QStringLiteral("label"));
    }

    void readsLabelsAndTheBibliography() {
        const QList<LatexProject::Entry> labels = LatexProject::labels(
            QStringLiteral("\\section{A}\\label{sec:a}\n% \\label{gone}\n\\label{eq:b} \\label{eq:c}\n"),
            QStringLiteral("main.tex"));
        QCOMPARE(labels.size(), 3);
        QCOMPARE(labels.at(0).key, QStringLiteral("sec:a"));
        QCOMPARE(labels.at(0).detail, QStringLiteral("main.tex:1"));
        QCOMPARE(labels.at(2).detail, QStringLiteral("main.tex:3"));

        const QList<LatexProject::Entry> entries = LatexProject::bibEntries(QStringLiteral(
            "@string{tug = \"TeX Users Group\"}\n"
            "@book{knuth1984,\n  author = {Knuth, Donald E.},\n  title = {The {\\TeX}book},\n  year = 1984,\n}\n"
            "@Article{lamport,\n  Author = \"Leslie Lamport and Someone Else\",\n  Title = {{LaTeX}: A Document Preparation System},\n  date = {1986-05},\n}\n"));
        QCOMPARE(entries.size(), 2);
        QCOMPARE(entries.at(0).key, QStringLiteral("knuth1984"));
        QCOMPARE(entries.at(0).detail, QStringLiteral("Knuth 1984 — The \\TeXbook"));
        QCOMPARE(entries.at(1).key, QStringLiteral("lamport"));
        QCOMPARE(entries.at(1).detail, QStringLiteral("Lamport 1986 — LaTeX: A Document Preparation System"));

        QCOMPARE(LatexProject::bibItems(QStringLiteral("\\bibitem[K84]{knuth} x\n%\\bibitem{no}")).size(), 1);
        QCOMPARE(LatexProject::environments(
                     QStringLiteral("\\newtheorem{claim}{Claim}\n\\begin{claim}\\end{claim}\\begin{align*}")),
                 QStringList({QStringLiteral("claim"), QStringLiteral("align*")}));

        const QVariantList matches = LatexProject::filter(
            {{QStringLiteral("fig:plot"), QString()}, {QStringLiteral("sec:figures"), QString()},
             {QStringLiteral("Fig:other"), QString()}, {QStringLiteral("eq:one"), QString()}},
            QStringLiteral("fig"));
        QCOMPARE(matches.size(), 3);
        // Those starting with it first, in their order, then the others.
        QCOMPARE(matches.at(0).toMap().value(QStringLiteral("label")).toString(), QStringLiteral("fig:plot"));
        QCOMPARE(matches.at(1).toMap().value(QStringLiteral("label")).toString(), QStringLiteral("Fig:other"));
        QCOMPARE(matches.at(2).toMap().value(QStringLiteral("label")).toString(), QStringLiteral("sec:figures"));
    }

    void indexesAProject() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&dir](const QString &name, const QByteArray &data) {
            QDir(dir.path()).mkpath(QFileInfo(dir.filePath(name)).path());
            QFile file(dir.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(data);
        };
        write(QStringLiteral("main.tex"), "\\documentclass{article}\\begin{document}\\label{sec:main}\\input{chap/one}\\end{document}");
        write(QStringLiteral("main.pdf"), "%PDF");
        write(QStringLiteral("chap/one.tex"), "\\label{sec:one}\\begin{claim}");
        write(QStringLiteral("refs.bib"), "@misc{web, title={A Site}}");
        write(QStringLiteral("img/plot.png"), "png");
        write(QStringLiteral(".omatex/main.tex"), "\\label{hidden}");

        LatexProject project;
        project.scan(dir.path());
        const auto keys = [&project](const QString &kind) {
            QStringList found;
            for (const LatexProject::Entry &entry : project.entries(kind))
                found << entry.key;
            return found;
        };
        QCOMPARE(keys(QStringLiteral("label")), QStringList({QStringLiteral("sec:main"), QStringLiteral("sec:one")}));
        QCOMPARE(keys(QStringLiteral("citation")), QStringList({QStringLiteral("web")}));
        QCOMPARE(keys(QStringLiteral("input")), QStringList({QStringLiteral("chap/one"), QStringLiteral("main")}));
        // The built PDF is no picture to include.
        QCOMPARE(keys(QStringLiteral("graphic")), QStringList({QStringLiteral("img/plot.png")}));
        QCOMPARE(keys(QStringLiteral("environment")).first(), QStringLiteral("claim"));

        // The editor's text of a file counts in place of the saved one.
        project.setLiveText(dir.filePath(QStringLiteral("chap/one.tex")), QStringLiteral("\\label{sec:new}"));
        QCOMPARE(keys(QStringLiteral("label")), QStringList({QStringLiteral("sec:main"), QStringLiteral("sec:new")}));
    }

    void usesTheMainFileChosenInTheTree() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QDir(dir.path()).mkpath(QStringLiteral("parts/deep"));
        const auto write = [&dir](const QString &name, const QByteArray &data) {
            QFile file(dir.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(data);
        };
        write(QStringLiteral("thesis.tex"), "\\documentclass{book}");
        write(QStringLiteral("slides.tex"), "\\documentclass{beamer}");
        write(QStringLiteral("parts/deep/x.tex"), "Some text.");
        const QString thesis = QDir::cleanPath(dir.filePath(QStringLiteral("thesis.tex")));
        const QString deep = dir.filePath(QStringLiteral("parts/deep/x.tex"));
        const QVariantMap chosen{{QDir::cleanPath(dir.path()), thesis}};

        QCOMPARE(LatexBuild::chosenMainFor(deep, chosen), thesis);
        QCOMPARE(LatexBuild::mainFileFor(deep, chosen), thesis);
        // A document of its own still builds itself.
        QCOMPARE(LatexBuild::mainFileFor(dir.filePath(QStringLiteral("slides.tex")), chosen),
                 QDir::cleanPath(dir.filePath(QStringLiteral("slides.tex"))));
        QVERIFY(LatexBuild::chosenMainFor(deep, {}).isEmpty());
    }

    void completesReferencesWhileTyping() {
        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *menu = window->findChild<QObject *>(QStringLiteral("completeMenu"));
        QVERIFY(editor);
        QVERIFY(menu);
        const auto type = [window](const QString &text) {
            for (const QChar c : text)
                QTest::keyClick(window, c.toLatin1());
        };

        editor->setProperty("text", QStringLiteral("\\label{sec:intro}\\label{eq:main}\nSee "));
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        editor->setProperty("cursorPosition", editor->property("length").toInt());
        type(QStringLiteral("\\ref{"));
        QTRY_VERIFY(menu->property("opened").toBool());
        QCOMPARE(menu->property("items").toList().size(), 2);
        QTest::keyClick(window, 's');
        QTRY_COMPARE(menu->property("items").toList().size(), 1);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(editor->property("text").toString(),
                 QStringLiteral("\\label{sec:intro}\\label{eq:main}\nSee \\ref{sec:intro}"));
        QVERIFY(!menu->property("opened").toBool());

        // Escape puts it away for that argument; moving the caret does not
        // bring it back.
        type(QStringLiteral(" and \\eqref{"));
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QVERIFY(!menu->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Left);
        QTest::keyClick(window, Qt::Key_Right);
        QTest::qWait(50);
        QVERIFY(!menu->property("opened").toBool());
    }

    void tellsWhereTheCaretIsForTips() {
        const auto place = [](const QString &before, bool math = false) {
            return LatexProject::placeAt(before, math);
        };
        QCOMPARE(place(QStringLiteral("\\documentclass{article}\n\\usepackage{x}\n")), QStringLiteral("preamble"));
        const QString body = QStringLiteral("\\documentclass{article}\n\\begin{document}\n");
        QCOMPARE(place(body), QStringLiteral("text"));
        QCOMPARE(place(body + QStringLiteral("\\begin{itemize}\\item a")), QStringLiteral("list"));
        QCOMPARE(place(body + QStringLiteral("\\begin{itemize}\\item a\\end{itemize} b")), QStringLiteral("text"));
        // The innermost wins: a table inside a list item.
        QCOMPARE(place(body + QStringLiteral("\\begin{enumerate}\\item\\begin{tabular}{ll} a &")), QStringLiteral("table"));
        QCOMPARE(place(body + QStringLiteral("\\begin{figure}\\centering")), QStringLiteral("figure"));
        QCOMPARE(place(body + QStringLiteral("\\begin{itemize}\\item $x"), true), QStringLiteral("math"));
        // A commented begin opens nothing.
        QCOMPARE(place(body + QStringLiteral("% \\begin{itemize}\n")), QStringLiteral("text"));
        QVERIFY(!Backend::tipsFor(QStringLiteral("math")).isEmpty());
        QVERIFY(!Backend::tipsFor(QStringLiteral("text")).isEmpty());
    }

    void writesATipAroundTheSelection() {
        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QObject *panel = window->findChild<QObject *>(QStringLiteral("tipsPanel"));
        QVERIFY(editor);
        QVERIFY(panel);

        editor->setProperty("text", QStringLiteral("Let $a + b$ be"));
        QMetaObject::invokeMethod(editor, "forceActiveFocus");
        // In the formula, with "a + b" selected.
        QMetaObject::invokeMethod(editor, "select", Q_ARG(int, 5), Q_ARG(int, 10));
        QCOMPARE(backend.insideMath(7), true);
        QCOMPARE(backend.insideMath(2), false);
        QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
        QTRY_VERIFY(panel->property("opened").toBool());
        QCOMPARE(panel->property("heading").toString(), QStringLiteral("In a formula"));
        // The first tip is the fraction.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!panel->property("opened").toBool());
        QCOMPARE(editor->property("text").toString(), QStringLiteral("Let $\\frac{a + b}{}$ be"));
        QCOMPARE(editor->property("cursorPosition").toInt(), 16);
    }

    void insertsSymbolsFromThePalette() {
        Backend backend;
        const auto forgetDraft = qScopeGuard([&backend] { backend.discardRecovery(); });
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        QObject *palette = window->findChild<QObject *>(QStringLiteral("symbolPalette"));
        QVERIFY(palette);

        const auto pick = [&](const QString &query) {
            QTest::keyClick(window, Qt::Key_M, Qt::ControlModifier);
            QTRY_VERIFY(palette->property("opened").toBool());
            for (const QChar c : query)
                QTest::keyClick(window, c.toLatin1());
            QTRY_VERIFY(!palette->property("symbols").toList().isEmpty());
            QTest::keyClick(window, Qt::Key_Return);
            QTRY_VERIFY(!palette->property("visible").toBool());
        };

        // In the text a symbol comes inside $…$, the caret after it.
        editor->setProperty("text", QStringLiteral("Sia  un numero."));
        editor->setProperty("cursorPosition", 4);
        pick(QStringLiteral("varepsilon"));
        QTRY_COMPARE(editor->property("text").toString(), QStringLiteral("Sia $\\varepsilon$ un numero."));
        QCOMPARE(editor->property("cursorPosition").toInt(), 17);

        // In a formula it comes bare, a space before a letter after it.
        editor->setProperty("text", QStringLiteral("$x y$"));
        editor->setProperty("cursorPosition", 3);
        pick(QStringLiteral("leq"));
        QTRY_COMPARE(editor->property("text").toString(), QStringLiteral("$x \\leq y$"));

        // A command with an argument leaves the caret inside it.
        editor->setProperty("text", QStringLiteral("$$"));
        editor->setProperty("cursorPosition", 1);
        pick(QStringLiteral("frac"));
        QTRY_COMPARE(editor->property("text").toString(), QStringLiteral("$\\frac{}{}$"));
        QCOMPARE(editor->property("cursorPosition").toInt(), 7);

        // Words in either language find a symbol; Tab moves between categories.
        QTest::keyClick(window, Qt::Key_M, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        for (const char c : QByteArray("reali"))
            QTest::keyClick(window, c);
        QTRY_COMPARE(palette->property("symbols").toList().size(), 1);
        QCOMPARE(palette->property("current").toMap().value(QStringLiteral("package")).toString(),
                 QStringLiteral("amssymb"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!palette->property("visible").toBool());
        QCOMPARE(editor->property("text").toString(), QStringLiteral("$\\frac{}{}$"));
    }

    void writesFiguresForImages() {
        QCOMPARE(Backend::figureBody({QStringLiteral("figures/plot.png")}, false, false, false),
                 QStringLiteral("\\begin{figure}[htbp]\n  \\centering\n"
                                "  \\includegraphics[width=0.8\\linewidth]{figures/plot.png}\n"
                                "  \\caption{{{cursor}}}\\label{fig:plot}\n\\end{figure}"));
        // Inside a figure only the pictures; text around gets its own lines.
        QCOMPARE(Backend::figureBody({QStringLiteral("a.png"), QStringLiteral("b.pdf")}, true, true, true),
                 QStringLiteral("\n\\includegraphics[width=0.8\\linewidth]{a.png}\n"
                                "\\includegraphics[width=0.8\\linewidth]{b.pdf}\n"));
    }

    void pastesAndDropsImagesAsFigures() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        writeFile(dir.filePath(QStringLiteral("main.tex")),
                  "\\documentclass{article}\n\\usepackage{graphicx}\n\\begin{document}\nText.\n\\end{document}\n");
        Backend backend;
        const auto forgetDraft = qScopeGuard([&backend] { backend.discardRecovery(); });
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QMetaObject::invokeMethod(window, "requestOpen",
                                  Q_ARG(QVariant, QUrl::fromLocalFile(dir.filePath(QStringLiteral("main.tex")))));
        QTRY_COMPARE(backend.fileUrl(), QUrl::fromLocalFile(dir.filePath(QStringLiteral("main.tex"))));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        auto *editorItem = qobject_cast<QQuickItem *>(editor);
        editorItem->forceActiveFocus();
        // After "Text." on its line.
        const int afterText = int(editor->property("text").toString().indexOf(QStringLiteral("Text.")) + 5);
        editor->setProperty("cursorPosition", afterText);

        QImage picture(40, 30, QImage::Format_RGB32);
        picture.fill(Qt::darkCyan);
        QGuiApplication::clipboard()->setImage(picture);
        QTest::keyClick(window, Qt::Key_V, Qt::ControlModifier);
        QTRY_VERIFY(editor->property("text").toString().contains(QStringLiteral("\\begin{figure}")));
        const QString text = editor->property("text").toString();
        static const QRegularExpression graphic(QStringLiteral("\\{(figures/pasted-[0-9-]+\\.png)\\}"));
        const QRegularExpressionMatch match = graphic.match(text);
        QVERIFY2(match.hasMatch(), qPrintable(text));
        QVERIFY(QImage(dir.filePath(match.captured(1))).size() == QSize(40, 30));
        // On its own line after "Text.", the caret in the caption.
        QVERIFY(text.contains(QStringLiteral("Text.\n\\begin{figure}[htbp]")));
        const int caret = editor->property("cursorPosition").toInt();
        QCOMPARE(text.mid(caret - 9, 10), QStringLiteral("\\caption{}"));
        QCOMPARE(backend.status(), QStringLiteral("Added ") + match.captured(1));

        // Copied text that also comes as a picture pastes as text.
        auto *mixed = new QMimeData;
        mixed->setText(QStringLiteral("plain"));
        mixed->setImageData(picture);
        QGuiApplication::clipboard()->setMimeData(mixed);
        QCOMPARE(backend.pasteImage(0), QVariantMap());

        // Dropped files: one in the project stays put, a BMP becomes PNG,
        // a text file is no image.
        QImage(8, 8, QImage::Format_RGB32).save(dir.filePath(QStringLiteral("here.png")));
        QTemporaryDir outside;
        QImage(8, 8, QImage::Format_RGB32).save(outside.filePath(QStringLiteral("Moving Dot.bmp")));
        writeFile(outside.filePath(QStringLiteral("notes.txt")), "no image");
        const QVariantMap dropped = backend.importImages(
            {QUrl::fromLocalFile(dir.filePath(QStringLiteral("here.png"))),
             QUrl::fromLocalFile(outside.filePath(QStringLiteral("Moving Dot.bmp"))),
             QUrl::fromLocalFile(outside.filePath(QStringLiteral("notes.txt")))},
            0);
        QCOMPARE(dropped.value(QStringLiteral("paths")).toStringList(),
                 QStringList({QStringLiteral("here.png"), QStringLiteral("figures/moving-dot.png")}));
        QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("figures/moving-dot.png"))));
        QCOMPARE(backend.importImages({QUrl::fromLocalFile(outside.filePath(QStringLiteral("notes.txt")))}, 0)
                     .value(QStringLiteral("error")).toString(),
                 QStringLiteral("LaTeX cannot use these files as images"));

        // Without graphicx the status says what to load.
        editor->setProperty("text", QStringLiteral("\\documentclass{article}\n\\begin{document}\n\\end{document}\n"));
        QVERIFY(backend.importImages({QUrl::fromLocalFile(dir.filePath(QStringLiteral("here.png")))}, 0)
                    .value(QStringLiteral("status")).toString().contains(QStringLiteral("graphicx")));
        QGuiApplication::clipboard()->clear();
    }

    void findsWhatCanFold() {
        const QString text = QStringLiteral(
            "\\documentclass{article}\n"          // 1
            "\\begin{document}\n"                 // 2
            "\\section{One}\n"                    // 3
            "Text.\n"                             // 4
            "\\begin{itemize}\n"                  // 5
            "  \\item a % \\end{itemize}\n"       // 6
            "  \\begin{enumerate}\\item b\\end{enumerate}\n" // 7
            "\\end{itemize}\n"                    // 8
            "\n"                                  // 9
            "\\subsection{One.one}\n"             // 10
            "\\begin{verbatim}\n\\section{No}\n\\end{verbatim}\n" // 11-13
            "\\section{Two}\n"                    // 14
            "Last.\n"                             // 15
            "\\end{document}\n");                 // 16
        QList<QList<QVariant>> found;
        for (const LatexProject::FoldRange &range : LatexProject::foldRanges(text))
            found.append({range.start, range.end, range.kind});
        const QList<QList<QVariant>> expected{
            {3, 13, QStringLiteral("section")},
            {5, 7, QStringLiteral("environment")},
            {10, 13, QStringLiteral("section")},
            {11, 12, QStringLiteral("environment")},
            {14, 15, QStringLiteral("section")}};
        QCOMPARE(found, expected);
    }

    void foldsAndUnfoldsLines() {
        Backend backend;
        const auto forgetDraft = qScopeGuard([&backend] { backend.discardRecovery(); });
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->resize(1000, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        qobject_cast<QQuickItem *>(editor)->forceActiveFocus();
        const QString text = QStringLiteral(
            "\\section{One}\na\nb\nc\nd\n\n\\section{Two}\ne\n\\begin{itemize}\n\\item f\n\\item g\n\\end{itemize}\nh\n");
        editor->setProperty("text", text);
        QMetaObject::invokeMethod(window, "refreshFolds");
        QCOMPARE(window->property("foldList").toList().size(), 3);

        const auto top = [&](const QString &line) {
            QRectF box;
            QMetaObject::invokeMethod(editor, "positionToRectangle", Q_RETURN_ARG(QRectF, box),
                                      Q_ARG(int, int(editor->property("text").toString().indexOf(line))));
            return box.y();
        };
        const qreal twoBefore = top(QStringLiteral("\\section{Two}"));
        const qreal heightBefore = editor->property("contentHeight").toReal();

        // Folding "One" hides a … d; the text stays as it was.
        QVERIFY(backend.toggleFold(1));
        QTRY_VERIFY(top(QStringLiteral("\\section{Two}")) < twoBefore);
        QTRY_VERIFY(editor->property("contentHeight").toReal() < heightBefore);
        QCOMPARE(editor->property("text").toString(), text);
        QTRY_VERIFY(window->property("foldList").toList().at(0).toMap().value(QStringLiteral("folded")).toBool());

        // Down from its line steps over the fold, up comes back.
        editor->setProperty("cursorPosition", 3);
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_COMPARE(backend.lineAt(editor->property("cursorPosition").toInt()), 6);
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_COMPARE(backend.lineAt(editor->property("cursorPosition").toInt()), 1);
        // So do Right from the end of its line and Left back.
        QTest::keyClick(window, Qt::Key_End);
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(backend.lineAt(editor->property("cursorPosition").toInt()), 6);
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_COMPARE(editor->property("cursorPosition").toInt(), 13);
        QVERIFY(window->property("foldList").toList().at(0).toMap().value(QStringLiteral("folded")).toBool());

        // A jump into it, as a search makes, opens it.
        QMetaObject::invokeMethod(window, "goToLine", Q_ARG(QVariant, 3));
        QTRY_VERIFY(!window->property("foldList").toList().at(0).toMap().value(QStringLiteral("folded")).toBool());
        QTRY_COMPARE(top(QStringLiteral("\\section{Two}")), twoBefore);

        // Ctrl+Shift+F folds the innermost range around the caret: the list.
        editor->setProperty("cursorPosition", int(text.indexOf(QStringLiteral("\\item g"))));
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(window->property("foldList").toList().at(2).toMap().value(QStringLiteral("folded")).toBool());
        QCOMPARE(backend.lineAt(editor->property("cursorPosition").toInt()), 9);
        // Enter at the end of its line opens it, so the new line is in sight.
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!window->property("foldList").toList().at(2).toMap().value(QStringLiteral("folded")).toBool());

        // Ctrl+Shift+A shows everything.
        QVERIFY(backend.toggleFold(1));
        QVERIFY(backend.toggleFold(7));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
        const auto anyFolded = [&] {
            const QVariantList folds = window->property("foldList").toList();
            return std::any_of(folds.cbegin(), folds.cend(), [](const QVariant &range) {
                return range.toMap().value(QStringLiteral("folded")).toBool();
            });
        };
        QTRY_VERIFY(!anyFolded());
    }

    void readsTheSections() {
        const QList<LatexProject::OutlineItem> items = LatexProject::outlineItems(QStringLiteral(
            "\\chapter{Rings}\n"
            "% \\section{Gone}\n"
            "\\section*[Short]{Ideals of $\\mathbb{Z}$ and \\emph{quotients}}\\label{sec:i}\n"
            "\\input{chap/two}\n"
            "\\begin{verbatim}\n\\section{Code}\n\\end{verbatim}\n"
            "\\subsection{Open {brace}"));
        QCOMPARE(items.size(), 4);
        QCOMPARE(items.at(0).level, 1);
        QCOMPARE(items.at(0).title, QStringLiteral("Rings"));
        QCOMPARE(items.at(1).level, 2);
        QCOMPARE(items.at(1).line, 3);
        QCOMPARE(items.at(1).title, QStringLiteral("Ideals of $\\mathbb{Z}$ and quotients"));
        QCOMPARE(items.at(2).level, -1);
        QCOMPARE(items.at(2).title, QStringLiteral("chap/two"));
        QCOMPARE(items.at(3).line, 8);
        QCOMPARE(items.at(3).title, QStringLiteral("Open brace"));
    }

    void outlinesTheWholeProject() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QDir(dir.path()).mkpath(QStringLiteral("chap"));
        writeFile(dir.filePath(QStringLiteral("main.tex")),
                  "\\documentclass{book}\n\\begin{document}\n\\chapter{One}\n\\input{chap/a}\n\\chapter{Three}\n\\end{document}\n");
        writeFile(dir.filePath(QStringLiteral("chap/a.tex")), "\\section{Two}\n\\input{chap/a}\n");
        Backend backend;
        const auto forgetDraft = qScopeGuard([&backend] { backend.discardRecovery(); });
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QMetaObject::invokeMethod(window, "requestOpen",
                                  Q_ARG(QVariant, QUrl::fromLocalFile(dir.filePath(QStringLiteral("chap/a.tex")))));
        QTRY_COMPARE(backend.fileUrl(), QUrl::fromLocalFile(dir.filePath(QStringLiteral("chap/a.tex"))));

        // In reading order through the \input, which includes itself once.
        const QVariantList outline = backend.outline();
        QCOMPARE(outline.size(), 3);
        QCOMPARE(outline.at(0).toMap().value(QStringLiteral("title")).toString(), QStringLiteral("One"));
        QCOMPARE(outline.at(0).toMap().value(QStringLiteral("level")).toInt(), 0);
        QCOMPARE(outline.at(1).toMap().value(QStringLiteral("title")).toString(), QStringLiteral("Two"));
        QCOMPARE(outline.at(1).toMap().value(QStringLiteral("level")).toInt(), 1);
        QCOMPARE(outline.at(2).toMap().value(QStringLiteral("line")).toInt(), 5);

        QTest::keyClick(window, Qt::Key_O, Qt::ControlModifier | Qt::ShiftModifier);
        QObject *pane = window->findChild<QObject *>(QStringLiteral("outlinePane"));
        QTRY_VERIFY(pane);
        QTRY_COMPARE(pane->property("headings").toList().size(), 3);
        // The caret is in chap/a.tex, under "Two".
        QCOMPARE(pane->property("currentIndex").toInt(), 1);
        // Typing a section shows it a moment later.
        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        editor->setProperty("text", QStringLiteral("\\section{Two}\n\\section{Two and a half}\n"));
        QTRY_COMPARE(pane->property("headings").toList().size(), 4);
        // Clicking "Three" opens the main file at its line.
        backend.save();
        QTRY_VERIFY(!backend.modified());
        QMetaObject::invokeMethod(window, "showError", Q_ARG(QVariant, pane->property("headings").toList().at(3)));
        QTRY_COMPARE(backend.fileUrl(), QUrl::fromLocalFile(dir.filePath(QStringLiteral("main.tex"))));
    }

    void showsAnExistingPdfAtOnce() {
        // A PDF already beside the document shows as soon as it opens, not
        // only once a build writes it again.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString tex = dir.filePath(QStringLiteral("main.tex"));
        QFile file(tex);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("\\documentclass{article}\n\\begin{document}\nHi\n\\end{document}\n");
        file.close();
        {
            QPdfWriter writer(dir.filePath(QStringLiteral("main.pdf")));
            QPainter painter(&writer);
            painter.drawText(100, 100, QStringLiteral("Hi"));
        }

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));
        QObject *pane = window->findChild<QObject *>(QStringLiteral("pdfPane"));
        QVERIFY(pane);
        QVERIFY(!pane->property("ready").toBool());

        QMetaObject::invokeMethod(window.data(), "requestOpen", Q_ARG(QVariant, QUrl::fromLocalFile(tex)));
        QTRY_VERIFY_WITH_TIMEOUT(pane->property("ready").toBool(), 400);
    }

    void marksTheLinesABuildComplainedAbout() {
        QTextDocument document(QStringLiteral("one\ntwo\nthree"));
        LatexHighlighter highlighter(&document);
        highlighter.setTheme(true, QString(), QString(), QString(), QString());
        const auto background = [&document](int block) {
            const QTextLayout *layout = document.findBlockByNumber(block).layout();
            for (const QTextLayout::FormatRange &range : layout->formats()) {
                if (range.format.hasProperty(QTextFormat::BackgroundBrush))
                    return range.format.background().color();
            }
            return QColor();
        };
        QVERIFY(!background(1).isValid());

        highlighter.setIssueLines({{2, true}, {3, false}});
        QVERIFY(background(1).isValid());
        QVERIFY(background(2).isValid());
        QVERIFY(background(1) != background(2));
        QVERIFY(!background(0).isValid());

        highlighter.setIssueLines({});
        QVERIFY(!background(1).isValid());
    }

    void keepsTextColumnInsideNarrowWindows() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *editor = window->findChild<QObject *>(QStringLiteral("sourceEditor"));
        QVERIFY(editor);
        QObject *viewport = editor->parent();
        QVERIFY(viewport);
        // The editor alone, as with the PDF put away.
        window->setProperty("pdfOpen", false);

        // A resize reaches the window through its platform window, so the
        // bindings only see the new width once the events are delivered.
        const int minimumWidth = window->property("minimumWidth").toInt();
        window->setProperty("width", minimumWidth);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("width").toInt(), minimumWidth);
        QVERIFY(editor->property("x").toInt() > 0);

        // A tiling compositor resizes below the minimum the window asks for.
        window->setProperty("width", 394);
        QCoreApplication::processEvents();
        QCOMPARE(window->property("width").toInt(), 394);
        QVERIFY(editor->property("width").toInt()
                <= viewport->property("width").toInt());
        QVERIFY(editor->property("x").toInt() >= 0);
    }

    void shortcutsDialogHasNoBindingLoop() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        // Material's Dialog derives implicitWidth from its content item; a bare
        // Label assigned as contentItem feeds back into that binding and QML
        // reports a binding loop for the dialog on every launch.
        BindingLoopCounter bindingLoops;

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        QObject *dialog = window->findChild<QObject *>(QStringLiteral("shortcutsDialog"));
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(dialog->property("implicitWidth").toReal() > 0, true);

        QCOMPARE(bindingLoops.count(), 0);
    }

    void shortcutReferenceFitsTheWindow_data() {
        QTest::addColumn<int>("windowWidth");
        QTest::addColumn<qreal>("scale");
        QTest::newRow("standard") << 1280 << qreal(1);
        QTest::newRow("narrow") << 394 << qreal(1);
        QTest::newRow("small-text") << 720 << qreal(0.5);
        QTest::newRow("large-text") << 720 << qreal(3);
        QTest::newRow("narrow-large-text") << 394 << qreal(3);
    }

    void shortcutReferenceFitsTheWindow() {
        QFETCH(int, windowWidth);
        QFETCH(qreal, scale);
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        Backend backend;
        backend.setDesktopTextScale(scale);
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        window->setMinimumWidth(0);
        window->setWidth(windowWidth);
        window->setHeight(520);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QTRY_VERIFY(window->isActive());
        QObject *dialog = window->findChild<QObject *>(QStringLiteral("shortcutsDialog"));
        QVERIFY(dialog);

        // All aliases open the dialog, and Escape closes it without changing text size.
        for (auto key : {Qt::Key_Slash, Qt::Key_Question, Qt::Key_F1}) {
            QTest::keyClick(window, key, key == Qt::Key_F1 ? Qt::NoModifier : Qt::ControlModifier);
            QTRY_VERIFY(dialog->property("opened").toBool());
            QTest::keyClick(window, Qt::Key_Minus, Qt::ControlModifier);
            QCOMPARE(backend.textScale(), scale);
            QVERIFY(dialog->property("x").toReal() >= 0);
            QVERIFY(dialog->property("y").toReal() >= 0);
            QVERIFY(dialog->property("x").toReal() + dialog->property("width").toReal()
                    <= window->width());
            QVERIFY(dialog->property("y").toReal() + dialog->property("height").toReal()
                    <= window->height());
            auto *grid = dialog->findChild<QQuickItem *>(QStringLiteral("shortcutsGrid"));
            QVERIFY(grid);
            QCoreApplication::processEvents();
            for (auto *row : grid->childItems()) {
                if (!row->inherits("QQuickRowLayout")) continue;
                QVERIFY(row->x() + row->width() <= grid->width() + 1);
                for (auto *label : row->childItems())
                    QVERIFY(label->x() + label->width() <= row->width() + 1);
            }
            QTest::keyClick(window, Qt::Key_Escape);
            QTRY_VERIFY(!dialog->property("visible").toBool());
        }
    }

    void remembersLastSaveDirectory() {
        QTemporaryDir saveDirectory;
        QVERIFY(saveDirectory.isValid());

        const QString savedPath = saveDirectory.filePath(QStringLiteral("first.tex"));
        Backend savedDocument;
        savedDocument.saveAs(QUrl::fromLocalFile(savedPath));

        Backend nextDocument;
        QSignalSpy saveDialogSpy(&nextDocument, &Backend::saveDialogRequested);
        nextDocument.saveAsDialog();
        QCOMPARE(saveDialogSpy.count(), 1);

        const QUrl suggestedUrl = saveDialogSpy.takeFirst().constFirst().toUrl();
        QCOMPARE(QFileInfo(suggestedUrl.toLocalFile()).absolutePath(),
                 saveDirectory.path());
        QCOMPARE(QFileInfo(suggestedUrl.toLocalFile()).fileName(),
                 QStringLiteral("Untitled.tex"));

        QSettings().setValue(QStringLiteral("file/lastSaveDirectory"),
                             saveDirectory.filePath(QStringLiteral("missing")));
        Backend fallbackDocument;
        QSignalSpy fallbackDialogSpy(&fallbackDocument, &Backend::saveDialogRequested);
        fallbackDocument.saveAsDialog();
        const QUrl fallbackUrl = fallbackDialogSpy.takeFirst().constFirst().toUrl();
        QCOMPARE(QFileInfo(fallbackUrl.toLocalFile()).absolutePath(), QDir::homePath());
    }

    void savesTheCharactersItOpened() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("spaces.md"));
        // A non-breaking space and a line separator, which plain text
        // export turns into a space and a newline.
        const QByteArray original("prix\xc2\xa0" "10\nfirst\xe2\x80\xa8second\n");
        writeFile(path, original);

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.open(QUrl::fromLocalFile(path));
        QVERIFY(!backend.modified());

        QTextCursor cursor(backend.m_document);
        cursor.movePosition(QTextCursor::End);
        cursor.insertText(QStringLiteral("more"));
        QVERIFY(backend.editorTextChanged());
        cursor.deletePreviousChar();
        cursor.deletePreviousChar();
        cursor.deletePreviousChar();
        cursor.deletePreviousChar();
        QVERIFY(backend.editorTextChanged());
        // Back to what was opened, so nothing is unsaved.
        QVERIFY(!backend.modified());

        cursor.insertText(QStringLiteral("more"));
        QVERIFY(backend.editorTextChanged());
        backend.save();
        QCOMPARE(readFile(path), original + "more");
    }

    void autoSavesTitledDocumentsAfterEdits() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("draft.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);

        // Give the document a home on disk, then edit it without saving again.
        backend.saveAs(QUrl::fromLocalFile(path));
        QSignalSpy savedSpy(&backend, &Backend::saveSucceeded);
        editor->setProperty("text", QStringLiteral("auto-saved body"));
        QVERIFY(backend.editorTextChanged());

        // The debounced timer should flush to disk with no manual save.
        QTRY_VERIFY(savedSpy.count() >= 1);
        QVERIFY(!backend.modified());

        QFile written(path);
        QVERIFY(written.open(QIODevice::ReadOnly | QIODevice::Text));
        QCOMPARE(QString::fromUtf8(written.readAll()),
                 QStringLiteral("auto-saved body"));
    }

    void doesNotAutoSaveUntitledDocuments() {
        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);

        QSignalSpy savedSpy(&backend, &Backend::saveSucceeded);
        QSignalSpy saveDialogSpy(&backend, &Backend::saveDialogRequested);
        editor->setProperty("text", QStringLiteral("nameless draft"));
        QVERIFY(backend.editorTextChanged());

        // Wait past the auto-save debounce: an untitled draft must never auto-save
        // or silently raise the save picker. Crash recovery still covers it.
        QTest::qWait(1800);
        QCOMPARE(savedSpy.count(), 0);
        QCOMPARE(saveDialogSpy.count(), 0);
        QVERIFY(backend.modified());
        // Leave no draft behind for the next test's backend to recover.
        backend.discardRecovery();
    }

    void holdsAutoSaveWhenTheFileChangesElsewhere() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("shared.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.saveAs(QUrl::fromLocalFile(path));
        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);

        // Another program writes while our auto-save is pending.
        editor->setProperty("text", QStringLiteral("mine"));
        QVERIFY(backend.editorTextChanged());
        writeFile(path, "theirs");

        // Their version survives the debounce, and further typing.
        QTRY_VERIFY(externalChangeSpy.count() >= 1);
        editor->setProperty("text", QStringLiteral("mine, still typing"));
        QVERIFY(backend.editorTextChanged());
        QTest::qWait(1200);
        QCOMPARE(readFile(path), QByteArray("theirs"));
        QVERIFY(backend.modified());

        // Keeping our version is a choice to overwrite, so auto-save resumes.
        backend.keepExternalVersion();
        QTRY_COMPARE(readFile(path), QByteArray("mine, still typing"));
        QVERIFY(!backend.modified());
    }

    void checksTheFileBeforeEachAutoSave() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("unwatched.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.saveAs(QUrl::fromLocalFile(path));
        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);

        // Change the file without the watcher seeing it, then let auto-save run.
        writeFileUnwatched(backend, path, "theirs");
        editor->setProperty("text", QStringLiteral("mine"));
        QVERIFY(backend.editorTextChanged());

        QTRY_VERIFY(externalChangeSpy.count() >= 1);
        QTest::qWait(700);
        QCOMPARE(readFile(path), QByteArray("theirs"));
        QVERIFY(backend.modified());
        backend.discardRecovery();
    }

    void resumesAutoSaveOnlyAfterAnExplicitSave() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("dismissed.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.saveAs(QUrl::fromLocalFile(path));
        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);

        writeFile(path, "theirs");
        QTRY_VERIFY(externalChangeSpy.count() >= 1);

        // The prompt is dismissed (Escape): neither reload nor keep is chosen.
        editor->setProperty("text", QStringLiteral("mine"));
        QVERIFY(backend.editorTextChanged());
        QTest::qWait(1200);
        QCOMPARE(readFile(path), QByteArray("theirs"));

        backend.save();
        QCOMPARE(readFile(path), QByteArray("mine"));

        editor->setProperty("text", QStringLiteral("mine, auto-saved again"));
        QVERIFY(backend.editorTextChanged());
        QTRY_COMPARE(readFile(path), QByteArray("mine, auto-saved again"));
    }

    void resumesAutoSaveAfterReloading() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("reloaded.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.saveAs(QUrl::fromLocalFile(path));
        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);

        writeFile(path, "theirs");
        QTRY_VERIFY(externalChangeSpy.count() >= 1);
        backend.reloadFromDisk();
        QCOMPARE(editor->property("text").toString(), QStringLiteral("theirs"));

        editor->setProperty("text", QStringLiteral("theirs, edited"));
        QVERIFY(backend.editorTextChanged());
        QTRY_COMPARE(readFile(path), QByteArray("theirs, edited"));
    }

    // Saving writes UTF-8 with plain line endings, so a file holding anything
    // else is only rewritten by an explicit save, never by typing.
    void keepsOtherEncodingsAndLineEndingsOutOfAutoSave() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QList<QByteArray> originals{QByteArray("one\r\ntwo\r\n"),
                                          QByteArray("caf\xe9\n"),
                                          QByteArray("\xEF\xBB\xBFhello\n")};
        for (const QByteArray &original : originals) {
            const QString path = directory.filePath(QStringLiteral("kept.md"));
            writeFile(path, original);

            Backend backend;
            QScopedPointer<QObject> editor(makeEditor(backend));
            QVERIFY(editor);
            backend.open(QUrl::fromLocalFile(path));
            QVERIFY(backend.status().contains(QStringLiteral("Auto-save is off")));

            editor->setProperty("text", QStringLiteral("changed\n"));
            QVERIFY(backend.editorTextChanged());
            QVERIFY(!backend.m_autoSaveTimer.isActive());
            QTest::qWait(700);
            QCOMPARE(readFile(path), original);

            // Keeping our version over an outside edit does not lift it either.
            backend.keepExternalVersion();
            QVERIFY(!backend.m_autoSaveTimer.isActive());

            // An explicit save still writes.
            backend.save();
            QCOMPARE(readFile(path), QByteArray("changed\n"));
        }
    }

    void holdsAutoSaveWhileTheWriterDecides() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("deciding.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.saveAs(QUrl::fromLocalFile(path));
        QSignalSpy savedSpy(&backend, &Backend::saveSucceeded);

        // Closing right after typing opens the unsaved-changes prompt.
        editor->setProperty("text", QStringLiteral("undecided"));
        QVERIFY(backend.editorTextChanged());
        backend.holdAutoSave(true);
        QTest::qWait(1200);
        QCOMPARE(savedSpy.count(), 0);
        QCOMPARE(readFile(path), QByteArray());

        // Cancel lets auto-save carry on.
        backend.holdAutoSave(false);
        QTRY_COMPARE(readFile(path), QByteArray("undecided"));
    }

    void startsANamedFileThatIsNotThereYet() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("new.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        QSignalSpy externalSpy(&backend, &Backend::externalChangeDetected);

        backend.openOrStartFile(QUrl::fromLocalFile(path));
        QCOMPARE(backend.fileName(), QStringLiteral("new.md"));
        QCOMPARE(backend.status(), QStringLiteral("New file new.md"));
        QVERIFY(!backend.modified());
        QVERIFY(!QFileInfo::exists(path));

        // Typing does not auto-save the file into existence.
        editor->setProperty("text", QStringLiteral("first words"));
        QVERIFY(backend.editorTextChanged());
        QVERIFY(backend.modified());
        QTest::qWait(800);
        QVERIFY(!QFileInfo::exists(path));

        // The first save lands on the name given, without asking for one.
        QSignalSpy saveAsSpy(&backend, &Backend::saveDialogRequested);
        backend.save();
        QCOMPARE(saveAsSpy.count(), 0);
        QCOMPARE(readFile(path), QByteArray("first words"));
        QVERIFY(!backend.modified());

        // From then on it is an ordinary file, auto-saved like any other.
        editor->setProperty("text", QStringLiteral("more words"));
        QVERIFY(backend.editorTextChanged());
        QTRY_COMPARE(readFile(path), QByteArray("more words"));
        QCOMPARE(externalSpy.count(), 0);
    }

    void refusesANewFileInAMissingFolder() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("missing/new.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.openOrStartFile(QUrl::fromLocalFile(path));
        QCOMPARE(backend.status(), QStringLiteral("Could not open new.md."));
        QVERIFY(backend.fileName() != QStringLiteral("new.md"));
    }

    void namesARelativeFileByItsFullPath() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString previous = QDir::currentPath();
        QVERIFY(QDir::setCurrent(directory.path()));

        Backend backend;
        backend.openOrStartFile(QUrl::fromLocalFile(QStringLiteral("relative.md")));
        QDir::setCurrent(previous);

        // A recovery draft written later must not depend on the directory.
        QCOMPARE(backend.fileUrl().toLocalFile(),
                 QDir(directory.path()).absoluteFilePath(QStringLiteral("relative.md")));
    }

    void saysWhenARecoveredDraftKeepsAFileFromOpening() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("asked.md"));
        writeFile(path, "on disk");

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        // As after restoring a draft: the window holds unsaved text.
        editor->setProperty("text", QStringLiteral("recovered"));
        QVERIFY(backend.editorTextChanged());

        backend.openOrStartFile(QUrl::fromLocalFile(path));
        QCOMPARE(backend.status(),
                 QStringLiteral("Recovered unsaved changes; asked.md was not opened."));
        QCOMPARE(editor->property("text").toString(), QStringLiteral("recovered"));
        backend.discardRecovery();
    }

    void dropsAPendingCloseWhenItsSaveFails() {
        const QString mainQmlPath = QFINDTESTDATA("../src/Main.qml");
        QVERIFY(!mainQmlPath.isEmpty());

        Backend backend;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        QQmlComponent component(&engine, QUrl::fromLocalFile(mainQmlPath));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));

        // The writer chose Save in the close prompt, and the save failed.
        window->setProperty("pendingAction", QStringLiteral("close"));
        window->setProperty("awaitingPendingSave", true);
        QSignalSpy failedSpy(&backend, &Backend::saveFailed);
        backend.saveAs(QUrl::fromLocalFile(QStringLiteral("/nonexistent-dir/x.md")));
        QCOMPARE(failedSpy.count(), 1);

        // A later save, such as an auto-save, must not close the window.
        QCOMPARE(window->property("pendingAction").toString(), QString());
        QVERIFY(!window->property("awaitingPendingSave").toBool());
    }

    void savesInAFolderItCannotWriteNewFilesIn() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("shared.md"));
        writeFile(path, "before");
        QFile::setPermissions(directory.path(), QFile::ReadOwner | QFile::ExeOwner);

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.open(QUrl::fromLocalFile(path));
        editor->setProperty("text", QStringLiteral("after"));
        QVERIFY(backend.editorTextChanged());
        backend.save();
        QFile::setPermissions(directory.path(),
                              QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        QVERIFY(!backend.modified());
        QCOMPARE(readFile(path), QByteArray("after"));
    }

    void removesARecoveryDraftItCannotRead() {
        Backend backend;
        const QString draft = backend.m_recoveryPath;
        QVERIFY(!draft.isEmpty());
        writeFile(draft, "not json");

        // Attaching the document is when a draft is restored.
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        QVERIFY(!QFileInfo::exists(draft));
        QVERIFY(!backend.modified());
    }

    void keepsWatchingAFileReplacedFromOutside() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("watched.md"));
        writeFile(path, "first");

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.open(QUrl::fromLocalFile(path));
        QSignalSpy externalSpy(&backend, &Backend::externalChangeDetected);

        // Editors and sync tools often replace a file rather than write into it.
        const QString replacement = directory.filePath(QStringLiteral("replacement"));
        writeFile(replacement, "second");
        QVERIFY(QFile::remove(path));
        QVERIFY(QFile::rename(replacement, path));
        QTRY_VERIFY(externalSpy.count() >= 1);
        QTRY_VERIFY(backend.m_fileWatcher.files().contains(path));
    }

    void keepsTheWritersTextWhenTheChangeDialogIsDismissed() {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport QtQuick.Controls\nApplicationWindow {"
                          " property alias dialog: dialog\n"
                          " ExternalChangeDialog { id: dialog } }",
                          QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> window(component.create());
        QVERIFY(window);
        QObject *dialog = window->property("dialog").value<QObject *>();
        QVERIFY(dialog);
        QSignalSpy keepSpy(dialog, SIGNAL(keepRequested()));
        QSignalSpy reloadSpy(dialog, SIGNAL(reloadRequested()));

        // Escape closes it without a choice. Keeping over a changed file
        // would let auto-save write the editor's text over the outside edit.
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(keepSpy.count(), 0);
        QCOMPARE(reloadSpy.count(), 0);

        // A removed file's text is kept as unsaved, so it is not lost on close.
        QVERIFY(dialog->setProperty("deleted", true));
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
        QTRY_COMPARE(keepSpy.count(), 1);
        QCOMPARE(reloadSpy.count(), 0);
    }

    void externalChangeDialogIgnoresABareLetter() {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport QtQuick.Controls\nApplicationWindow {"
                          " width: 640; height: 420; visible: true\n"
                          " property alias dialog: dialog\n"
                          " ExternalChangeDialog { id: dialog; locallyModified: true } }",
                          QUrl::fromLocalFile(QFINDTESTDATA("../src/Main.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *window = qobject_cast<QQuickWindow *>(object.data());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *dialog = window->property("dialog").value<QObject *>();
        QVERIFY(dialog);
        QSignalSpy keepSpy(dialog, SIGNAL(keepRequested()));
        QSignalSpy reloadSpy(dialog, SIGNAL(reloadRequested()));

        // It comes up on its own, often mid-sentence, and Reload throws the
        // writer's changes away, so the next letter typed must not choose.
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        for (char c : QByteArrayLiteral("rk"))
            QTest::keyClick(window, c);
        QTest::keyClick(window, Qt::Key_R, Qt::AltModifier);
        QTest::keyClick(window, Qt::Key_K, Qt::AltModifier);
        QVERIFY(dialog->property("opened").toBool());
        QCOMPARE(keepSpy.count(), 0);
        QCOMPARE(reloadSpy.count(), 0);
    }

    void opensAnExistingFileFromTheCommandLine() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("notes.md"));
        writeFile(path, "already here");

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.openOrStartFile(QUrl::fromLocalFile(path));
        QCOMPARE(editor->property("text").toString(), QStringLiteral("already here"));
        QCOMPARE(backend.status(), QStringLiteral("Opened notes.md"));
    }

    void keepsDiscardedChangesOutOfTheFile() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("draft.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        editor->setProperty("text", QStringLiteral("original"));
        QVERIFY(backend.editorTextChanged());
        backend.saveAs(QUrl::fromLocalFile(path));

        // The writer edits, then picks Discard to open a file that fails.
        backend.holdAutoSave(true);
        editor->setProperty("text", QStringLiteral("changes to throw away"));
        QVERIFY(backend.editorTextChanged());
        backend.discardRecovery();
        backend.open(QUrl::fromLocalFile(directory.filePath(QStringLiteral("missing.md"))));
        backend.holdAutoSave(false);

        QTest::qWait(800);
        QCOMPARE(readFile(path), QByteArray("original"));
    }

    void forgetsTheSavedTextWhenTheFileChangedUnseen() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("draft.md"));

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        editor->setProperty("text", QStringLiteral("original"));
        QVERIFY(backend.editorTextChanged());
        backend.saveAs(QUrl::fromLocalFile(path));

        // The file changes without the watcher noticing; the pre-save check
        // catches it.
        QSignalSpy externalSpy(&backend, &Backend::externalChangeDetected);
        writeFileUnwatched(backend, path, "theirs");
        editor->setProperty("text", QStringLiteral("mine"));
        QVERIFY(backend.editorTextChanged());
        QTRY_VERIFY(externalSpy.count() >= 1);

        // Undoing back to the old text is not a return to what is on disk.
        editor->setProperty("text", QStringLiteral("original"));
        QVERIFY(backend.editorTextChanged());
        QVERIFY(backend.modified());
        backend.discardRecovery();
    }

    void doesNotAutoSaveARecoveredDraftOverItsFile() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("recovered.md"));
        const QUrl url = QUrl::fromLocalFile(path);

        {
            // A session that ends without saving leaves a recovery draft.
            Backend crashed;
            QScopedPointer<QObject> editor(makeEditor(crashed));
            QVERIFY(editor);
            crashed.saveAs(url);
            editor->setProperty("text", QStringLiteral("draft"));
            crashed.m_autoSaveSuspended = true; // stand in for a crash before auto-save
            QVERIFY(crashed.editorTextChanged());
            QTest::qWait(1000);
        }
        QCOMPARE(readFile(path), QByteArray());

        // The file moves on before Omatex comes back.
        writeFile(path, "newer on disk");

        // Earlier tests may have left drafts of their own; claim until ours.
        for (int attempt = 0; attempt < 100; ++attempt) {
            Backend restored;
            QScopedPointer<QObject> editor(makeEditor(restored));
            QVERIFY(editor);
            if (restored.fileUrl() != url) {
                restored.discardRecovery();
                continue;
            }

            QCOMPARE(editor->property("text").toString(), QStringLiteral("draft"));
            editor->setProperty("text", QStringLiteral("draft, edited"));
            QVERIFY(restored.editorTextChanged());
            QTest::qWait(1200);
            QCOMPARE(readFile(path), QByteArray("newer on disk"));
            QVERIFY(restored.modified());

            restored.save();
            QCOMPARE(readFile(path), QByteArray("draft, edited"));
            return;
        }
        QFAIL("The recovery draft was not restored.");
    }

    void revertsEmptyDocumentToCleanState() {
        Backend backend;
        QQuickTextDocument *quickDocument = attachTextEdit(&backend);
        QVERIFY(quickDocument);

        QVERIFY(!backend.modified());

        quickDocument->textDocument()->setPlainText(QStringLiteral("hello"));
        QVERIFY(backend.editorTextChanged());
        QVERIFY(backend.modified());

        quickDocument->textDocument()->setPlainText(QString());
        QVERIFY(backend.editorTextChanged());
        QVERIFY(!backend.modified());
    }

    void revertsSavedDocumentToCleanState() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const QString path = directory.filePath(QStringLiteral("doc.md"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        QCOMPARE(file.write("hello"), qint64(5));
        file.close();

        Backend backend;
        QQuickTextDocument *quickDocument = attachTextEdit(&backend);
        QVERIFY(quickDocument);

        backend.open(QUrl::fromLocalFile(path));
        QVERIFY(!backend.modified());

        quickDocument->textDocument()->setPlainText(QStringLiteral("hello world"));
        QVERIFY(backend.editorTextChanged());
        QVERIFY(backend.modified());

        quickDocument->textDocument()->setPlainText(QStringLiteral("hello"));
        QVERIFY(backend.editorTextChanged());
        QVERIFY(!backend.modified());
    }

    void keepsADocumentUnsavedAfterItsFileDisappears() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const QString path = directory.filePath(QStringLiteral("gone.md"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
        QCOMPARE(file.write("hello"), qint64(5));
        file.close();

        Backend backend;
        QQuickTextDocument *quickDocument = attachTextEdit(&backend);
        QVERIFY(quickDocument);

        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);
        backend.open(QUrl::fromLocalFile(path));
        QVERIFY(!backend.modified());

        QVERIFY(QFile::remove(path));
        QTRY_COMPARE(externalChangeSpy.count(), 1);

        // The writer can dismiss the dialog without picking a version, so the
        // text the deleted file used to hold is not a saved state to return to.
        quickDocument->textDocument()->setPlainText(QStringLiteral("hello world"));
        QVERIFY(backend.editorTextChanged());
        quickDocument->textDocument()->setPlainText(QStringLiteral("hello"));
        QVERIFY(backend.editorTextChanged());
        QVERIFY(backend.modified());

        // Nor is emptying it: an empty document only reads as clean while there
        // is no file behind it.
        quickDocument->textDocument()->setPlainText(QString());
        QVERIFY(backend.editorTextChanged());
        QVERIFY(backend.modified());
    }

    void treatsAFileRemovedAndWrittenAgainAsChanged() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("replaced.md"));
        writeFile(path, "hello");

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.open(QUrl::fromLocalFile(path));
        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);

        // The watcher sees the file gone before it is written again.
        QVERIFY(QFile::remove(path));
        QTest::qWait(30);
        writeFile(path, "theirs");
        QTRY_COMPARE(externalChangeSpy.count(), 1);
        QCOMPARE(externalChangeSpy.first().at(0).toBool(), false);

        // The new file is watched, so later edits are noticed too.
        writeFile(path, "theirs, again");
        QTRY_COMPARE(externalChangeSpy.count(), 2);
        backend.reloadFromDisk();
        QCOMPARE(editor->property("text").toString(), QStringLiteral("theirs, again"));
    }

    void noticesARemovedFileComingBack() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("back.md"));
        writeFile(path, "hello");

        Backend backend;
        QScopedPointer<QObject> editor(makeEditor(backend));
        QVERIFY(editor);
        backend.open(QUrl::fromLocalFile(path));
        QSignalSpy externalChangeSpy(&backend, &Backend::externalChangeDetected);

        QVERIFY(QFile::remove(path));
        QTRY_COMPARE(externalChangeSpy.count(), 1);
        QCOMPARE(externalChangeSpy.last().at(0).toBool(), true);

        writeFile(path, "theirs");
        QTRY_COMPARE(externalChangeSpy.count(), 2);
        QCOMPARE(externalChangeSpy.last().at(0).toBool(), false);

        // And removed again before the writer answers.
        QVERIFY(QFile::remove(path));
        QTRY_COMPARE(externalChangeSpy.count(), 3);
        QCOMPARE(externalChangeSpy.last().at(0).toBool(), true);
    }

    void hidesReloadWhileTheFileIsRemoved() {
        const QString dialogPath = QFINDTESTDATA("../src/ExternalChangeDialog.qml");
        QVERIFY(!dialogPath.isEmpty());
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQuick\n"
                          "Window {\n"
                          "    width: 600; height: 400; visible: true\n"
                          "    property alias dialog: dialog\n"
                          "    ExternalChangeDialog { id: dialog; deleted: true }\n"
                          "}\n",
                          QUrl::fromLocalFile(QFileInfo(dialogPath).dir().filePath(
                              QStringLiteral("Harness.qml"))));
        QScopedPointer<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));
        QObject *dialog = window->property("dialog").value<QObject *>();
        QVERIFY(dialog);
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QObject *reload = dialog->findChild<QObject *>(QStringLiteral("reloadButton"));
        QVERIFY(reload);

        QVERIFY(!reload->property("visible").toBool());
        dialog->setProperty("deleted", false);
        QVERIFY(reload->property("visible").toBool());

        // Removed while Reload has the focus: Enter keeps the text instead.
        QVERIFY(QMetaObject::invokeMethod(reload, "forceActiveFocus"));
        QTRY_VERIFY(reload->property("activeFocus").toBool());
        dialog->setProperty("deleted", true);
        QObject *keep = dialog->findChild<QObject *>(QStringLiteral("keepButton"));
        QVERIFY(keep);
        QTRY_VERIFY(keep->property("activeFocus").toBool());
    }

private:
    // The character formats the highlighter gives a single line of text.
    static QList<QTextCharFormat> highlightedFormats(const QString &text) {
        QTextDocument document;
        document.setPlainText(text);
        LatexHighlighter highlighter(&document);
        highlighter.setTheme(true, "#101010", "#eeeeee", "#5584aa", "#23372b");
        highlighter.rehighlight();
        QList<QTextCharFormat> formats(text.length());
        for (const auto &range : document.firstBlock().layout()->formats()) {
            for (int i = range.start; i < range.start + range.length; ++i)
                formats[i] = range.format;
        }
        return formats;
    }

    // Points HOME at a scratch tree holding one colors.toml, and puts it back on the way out.
    struct ScopedTheme {
        explicit ScopedTheme(const QByteArray &palette) {
            const QString themeDirectory = home.path()
                + QStringLiteral("/.local/state/omarchy/current/theme");
            QFile colorsFile(themeDirectory + QStringLiteral("/colors.toml"));
            ok = home.isValid() && QDir().mkpath(themeDirectory)
                && qputenv("HOME", home.path().toUtf8())
                && colorsFile.open(QIODevice::WriteOnly | QIODevice::Text)
                && colorsFile.write(palette) == qint64(palette.size());
        }
        ~ScopedTheme() { qputenv("HOME", originalHome); }

        QTemporaryDir home;
        QByteArray originalHome = qgetenv("HOME");
        bool ok = false;
    };

    // Builds a minimal TextEdit and attaches its document to the backend, so
    // editorTextChanged() sees real edits. The engine outlives the returned
    // editor because it is a data member.
    QObject *makeEditor(Backend &backend) {
        QQmlComponent component(&m_engine);
        component.setData(
            "import QtQuick\nTextEdit { property var doc: textDocument }", QUrl());
        if (!component.isReady()) {
            qWarning() << component.errorString();
            return nullptr;
        }
        QObject *editor = component.create();
        if (editor)
            backend.attachDocument(editor->property("doc").value<QObject *>());
        return editor;
    }

    static void writeFile(const QString &path, const QByteArray &contents) {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(contents), qint64(contents.size()));
    }

    // Writes while the backend is not watching, as when an event is missed.
    static void writeFileUnwatched(Backend &backend, const QString &path,
                                   const QByteArray &contents) {
        backend.m_fileWatcher.removePath(path);
        writeFile(path, contents);
    }

    static QByteArray readFile(const QString &path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return file.readAll();
    }

    // Loads a bare TextEdit, attaches its document to the backend, and returns
    // the QQuickTextDocument. The engine and TextEdit are parented to the
    // backend so they outlive the helper call.
    QQuickTextDocument *attachTextEdit(Backend *backend) {
        auto *engine = new QQmlEngine(backend);
        auto *component = new QQmlComponent(engine);
        component->setData(R"QML(
            import QtQuick
            TextEdit { }
        )QML", QUrl::fromLocalFile(QStringLiteral("Harness.qml")));
        if (!component->isReady())
            return nullptr;

        QObject *editor = component->create();
        if (!editor)
            return nullptr;
        editor->setParent(backend);

        auto *quickDocument = qobject_cast<QQuickTextDocument *>(
            editor->property("textDocument").value<QObject *>());
        if (!quickDocument)
            return nullptr;

        backend->attachDocument(quickDocument);
        return quickDocument;
    }

    QQmlEngine m_engine;
    QTemporaryDir m_settingsDirectory;
};

QTEST_MAIN(OmatexTest)
#include "omatex_tests.moc"
