#include "latexhighlighter.h"

#include <QAbstractTextDocumentLayout>
#include <QColor>
#include <QFont>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextDocument>

#include <algorithm>
#include <utility>
#include <vector>

namespace {

bool escapedAt(const QString &text, int position) {
    int backslashes = 0;
    for (int i = position - 1; i >= 0 && text.at(i) == QLatin1Char('\\'); --i)
        ++backslashes;
    return backslashes % 2 != 0;
}

// The brace closing the one at open, on this line, or -1.
int matchingBrace(const QString &text, int open) {
    int depth = 0;
    for (int i = open; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('\\')) {
            ++i;
            continue;
        }
        if (c == QLatin1Char('{'))
            ++depth;
        else if (c == QLatin1Char('}') && --depth == 0)
            return i;
    }
    return -1;
}

LatexHighlighter::Kind argumentKind(const QString &command) {
    static const QStringList headings{
        QStringLiteral("part"), QStringLiteral("chapter"), QStringLiteral("section"),
        QStringLiteral("subsection"), QStringLiteral("subsubsection"), QStringLiteral("paragraph"),
        QStringLiteral("subparagraph"), QStringLiteral("title"), QStringLiteral("frametitle")};
    QString name = command;
    if (name.endsWith(QLatin1Char('*')))
        name.chop(1);
    if (headings.contains(name))
        return LatexHighlighter::Kind::Heading;
    if (name == QLatin1String("textbf"))
        return LatexHighlighter::Kind::Bold;
    if (name == QLatin1String("emph") || name == QLatin1String("textit"))
        return LatexHighlighter::Kind::Italic;
    return LatexHighlighter::Kind::Command;
}

} // namespace

LatexHighlighter::LatexHighlighter(QTextDocument *document)
    : QSyntaxHighlighter(document) {
    rebuildFormats();
}

const QStringList &LatexHighlighter::mathEnvironments() {
    static const QStringList environments{
        QStringLiteral("equation"), QStringLiteral("equation*"), QStringLiteral("align"),
        QStringLiteral("align*"), QStringLiteral("gather"), QStringLiteral("gather*"),
        QStringLiteral("multline"), QStringLiteral("multline*"), QStringLiteral("flalign"),
        QStringLiteral("flalign*"), QStringLiteral("alignat"), QStringLiteral("alignat*"),
        QStringLiteral("eqnarray"), QStringLiteral("eqnarray*"), QStringLiteral("displaymath"),
        QStringLiteral("math")};
    return environments;
}

const QStringList &LatexHighlighter::verbatimEnvironments() {
    static const QStringList environments{
        QStringLiteral("verbatim"), QStringLiteral("verbatim*"), QStringLiteral("Verbatim"),
        QStringLiteral("lstlisting"), QStringLiteral("minted"), QStringLiteral("comment")};
    return environments;
}

QList<LatexHighlighter::Token> LatexHighlighter::tokens(const QString &text, int &state) {
    QList<Token> out;
    const auto add = [&out](Kind kind, int start, int length) {
        if (length > 0)
            out.append({kind, start, length});
    };
    const int n = int(text.size());
    if (state < 0)
        state = Text;
    // A blank line ends a paragraph, and inline math with it.
    if ((state == InlineMath || state == ParenMath) && text.trimmed().isEmpty())
        state = Text;

    int i = 0;
    while (i < n) {
        if (isVerbatim(state)) {
            const QString end = QStringLiteral("\\end{%1}")
                .arg(verbatimEnvironments().value(state - Verbatim));
            const int at = int(text.indexOf(end, i));
            if (at < 0) {
                add(Kind::Verbatim, i, n - i);
                return out;
            }
            add(Kind::Verbatim, i, at - i);
            add(Kind::Environment, at, int(end.size()));
            i = at + int(end.size());
            state = Text;
            continue;
        }

        if (state != Text) {
            // Inside math: everything is math up to its closing delimiter.
            const QString environmentEnd = state >= MathEnvironment
                ? QStringLiteral("\\end{%1}").arg(mathEnvironments().value(state - MathEnvironment))
                : QString();
            int j = i;
            int closing = -1;
            int closingLength = 0;
            for (; j < n; ++j) {
                const QChar c = text.at(j);
                if (c == QLatin1Char('%')) {
                    add(Kind::Math, i, j - i);
                    add(Kind::Comment, j, n - j);
                    return out;
                }
                if (state == InlineMath && c == QLatin1Char('$')) {
                    closing = j;
                    closingLength = 1;
                    break;
                }
                if (state == DisplayMath && c == QLatin1Char('$')
                        && j + 1 < n && text.at(j + 1) == QLatin1Char('$')) {
                    closing = j;
                    closingLength = 2;
                    break;
                }
                if (c != QLatin1Char('\\'))
                    continue;
                const QStringView rest = QStringView(text).mid(j);
                if ((state == BracketMath && rest.startsWith(u"\\]"))
                        || (state == ParenMath && rest.startsWith(u"\\)"))) {
                    closing = j;
                    closingLength = 2;
                    break;
                }
                if (!environmentEnd.isEmpty() && rest.startsWith(environmentEnd)) {
                    closing = j;
                    closingLength = int(environmentEnd.size());
                    break;
                }
                ++j; // An escaped character, such as \$ or \\, stays math.
            }
            if (closing < 0) {
                add(Kind::Math, i, n - i);
                return out;
            }
            add(Kind::Math, i, closing - i);
            add(state >= MathEnvironment ? Kind::Environment : Kind::MathDelimiter,
                closing, closingLength);
            i = closing + closingLength;
            state = Text;
            continue;
        }

        const QChar c = text.at(i);
        if (c == QLatin1Char('%')) {
            add(Kind::Comment, i, n - i);
            return out;
        }
        if (c == QLatin1Char('$')) {
            const bool display = i + 1 < n && text.at(i + 1) == QLatin1Char('$');
            add(Kind::MathDelimiter, i, display ? 2 : 1);
            state = display ? DisplayMath : InlineMath;
            i += display ? 2 : 1;
            continue;
        }
        if (c == QLatin1Char('{') || c == QLatin1Char('}')) {
            add(Kind::Brace, i, 1);
            ++i;
            continue;
        }
        if (c != QLatin1Char('\\')) {
            ++i;
            continue;
        }

        if (i + 1 >= n) {
            add(Kind::Command, i, 1);
            ++i;
            continue;
        }
        const QChar next = text.at(i + 1);
        if (next == QLatin1Char('[') || next == QLatin1Char('(')) {
            add(Kind::MathDelimiter, i, 2);
            state = next == QLatin1Char('[') ? BracketMath : ParenMath;
            i += 2;
            continue;
        }
        if (!next.isLetter()) {
            // \\, \%, \$, \{, \, and the like.
            add(Kind::Command, i, 2);
            i += 2;
            continue;
        }
        int j = i + 1;
        while (j < n && text.at(j).isLetter())
            ++j;
        if (j < n && text.at(j) == QLatin1Char('*'))
            ++j;
        const QString name = text.mid(i + 1, j - i - 1);

        if ((name == QLatin1String("begin") || name == QLatin1String("end"))
                && j < n && text.at(j) == QLatin1Char('{')) {
            const int close = int(text.indexOf(QLatin1Char('}'), j));
            if (close > 0) {
                const QString environment = text.mid(j + 1, close - j - 1);
                add(Kind::Environment, i, close + 1 - i);
                i = close + 1;
                if (name == QLatin1String("begin")) {
                    const int math = int(mathEnvironments().indexOf(environment));
                    const int verbatim = int(verbatimEnvironments().indexOf(environment));
                    if (math >= 0)
                        state = MathEnvironment + math;
                    else if (verbatim >= 0)
                        state = Verbatim + verbatim;
                }
                continue;
            }
        }
        if ((name == QLatin1String("verb") || name == QLatin1String("verb*")) && j < n) {
            const int close = int(text.indexOf(text.at(j), j + 1));
            const int end = close < 0 ? n : close + 1;
            add(Kind::Command, i, j - i);
            add(Kind::Verbatim, j, end - j);
            i = end;
            continue;
        }

        add(Kind::Command, i, j - i);
        i = j;
        const Kind argument = argumentKind(name);
        if (argument == Kind::Command)
            continue;
        // A short title in brackets may come first, as in \section[Short]{Long}.
        if (i < n && text.at(i) == QLatin1Char('[')) {
            const int close = int(text.indexOf(QLatin1Char(']'), i));
            if (close > 0)
                i = close + 1;
        }
        if (i >= n || text.at(i) != QLatin1Char('{'))
            continue;
        const int close = matchingBrace(text, i);
        const int innerEnd = close < 0 ? n : close;
        add(Kind::Brace, i, 1);
        add(argument, i + 1, innerEnd - i - 1);
        // Commands inside the argument keep their own colour.
        int innerState = Text;
        const QList<Token> inner = tokens(text.mid(i + 1, innerEnd - i - 1), innerState);
        for (const Token &token : inner)
            add(token.kind, token.start + i + 1, token.length);
        if (close >= 0)
            add(Kind::Brace, close, 1);
        i = close < 0 ? n : close + 1;
    }
    return out;
}

QString LatexHighlighter::urlAt(const QString &text, int position) {
    static const QRegularExpression command(
        QStringLiteral("\\\\(?:url|href)\\{([^}]*)\\}(?:\\{[^}]*\\})?"));
    for (auto it = command.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        if (position >= match.capturedStart() && position < match.capturedEnd())
            return match.captured(1).trimmed();
    }
    return {};
}

// One setter for the whole theme, so a theme change rehighlights once.
void LatexHighlighter::setTheme(bool darkMode, const QString &background,
                                const QString &foreground, const QString &accent,
                                const QString &panelBackground, const QString &math,
                                const QString &muted) {
    if (m_darkMode == darkMode && m_customBackground == background
            && m_customForeground == foreground && m_customAccent == accent
            && m_customPanel == panelBackground && m_customMath == math && m_customMuted == muted)
        return;

    m_darkMode = darkMode;
    m_customBackground = background;
    m_customForeground = foreground;
    m_customAccent = accent;
    m_customPanel = panelBackground;
    m_customMath = math;
    m_customMuted = muted;
    rebuildFormats();
    rehighlightAll();
}

void LatexHighlighter::setIssueLines(const QHash<int, bool> &lines) {
    if (lines == m_issueLines)
        return;
    QList<int> touched = m_issueLines.keys() + lines.keys();
    m_issueLines = lines;
    if (!document())
        return;
    // Only the lines that gain or lose a mark change.
    std::sort(touched.begin(), touched.end());
    touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
    for (const int line : touched) {
        const QTextBlock block = document()->findBlockByNumber(line - 1);
        if (block.isValid())
            rehighlightBlock(block);
    }
}

void LatexHighlighter::refreshFont() {
    rebuildFormats();
    rehighlightAll();
}

void LatexHighlighter::setSearch(const QString &query, int currentMatchStart) {
    // An edit can carry the painted match away from an offset another match
    // now holds, so the offset matching is not enough to leave things be.
    const bool matchStayed = m_currentMatch.isNull() ? currentMatchStart < 0
                                                     : m_currentMatch.position() == currentMatchStart;
    if (m_searchQuery == query && m_currentMatchStart == currentMatchStart && matchStayed)
        return;
    const bool sameQuery = m_searchQuery == query;
    const QTextBlock left = m_currentMatch.isNull() ? QTextBlock() : m_currentMatch.block();
    m_searchQuery = query;
    if (!sameQuery)
        m_searchPattern = buildSearchPattern(query);
    m_currentMatchStart = currentMatchStart;
    m_currentMatch = QTextCursor();
    if (currentMatchStart >= 0 && document()) {
        m_currentMatch = QTextCursor(document());
        m_currentMatch.setPosition(qBound(0, currentMatchStart, document()->characterCount() - 1));
    }
    if (!sameQuery) {
        rehighlightAll();
        return;
    }

    // Only the current match moved, so restyle just the blocks it left and
    // entered rather than the whole document.
    const QTextBlock entered = m_currentMatch.isNull() ? QTextBlock() : m_currentMatch.block();
    if (left.isValid())
        rehighlightBlock(left);
    if (entered.isValid() && entered != left)
        rehighlightBlock(entered);
}

void LatexHighlighter::clearCurrentMatch() {
    m_currentMatchStart = -1;
    m_currentMatch = QTextCursor();
}

// QSyntaxHighlighter::rehighlight() marks the blocks dirty one at a time, and
// a laid-out document redoes layout work for the rest of itself after each
// one, so a full restyle grows with the square of its length. A null page
// size makes the layout skip that work, so restyle under one and lay the
// document out once when the real size comes back.
void LatexHighlighter::rehighlightAll() {
    QTextDocument *doc = document();
    if (!doc) {
        rehighlight();
        return;
    }
    const QSizeF pageSize = doc->pageSize();
    doc->setPageSize(QSizeF(0, 0));
    rehighlight();
    doc->setPageSize(pageSize);
    if (QAbstractTextDocumentLayout *layout = doc->documentLayout())
        layout->documentSize();
}

void LatexHighlighter::rebuildFormats() {
    const QColor text = !m_customForeground.isEmpty() ? QColor(m_customForeground)
        : (m_darkMode ? QColor(QStringLiteral("#eeeeee")) : QColor(QStringLiteral("#222324")));
    const QColor accent = !m_customAccent.isEmpty() ? QColor(m_customAccent)
        : (m_darkMode ? QColor(QStringLiteral("#5584aa")) : QColor(QStringLiteral("#2077b2")));
    const QColor muted = !m_customMuted.isEmpty() ? QColor(m_customMuted)
        : (m_darkMode ? QColor(QStringLiteral("#6c7079")) : QColor(QStringLiteral("#8a8e94")));
    const QColor math = !m_customMath.isEmpty() ? QColor(m_customMath) : accent;

    m_commandFormat = QTextCharFormat();
    m_commandFormat.setForeground(accent);

    m_environmentFormat = QTextCharFormat();
    m_environmentFormat.setForeground(accent);
    m_environmentFormat.setFontWeight(QFont::Bold);

    m_commentFormat = QTextCharFormat();
    m_commentFormat.setForeground(muted);
    m_commentFormat.setFontItalic(true);

    m_mathFormat = QTextCharFormat();
    m_mathFormat.setForeground(math);

    m_mathDelimiterFormat = QTextCharFormat();
    m_mathDelimiterFormat.setForeground(math);
    m_mathDelimiterFormat.setFontWeight(QFont::Bold);

    m_headingFormat = QTextCharFormat();
    m_headingFormat.setForeground(text);
    m_headingFormat.setFontWeight(QFont::Bold);

    m_boldFormat = QTextCharFormat();
    m_boldFormat.setFontWeight(QFont::Bold);

    m_italicFormat = QTextCharFormat();
    m_italicFormat.setFontItalic(true);

    m_verbatimFormat = QTextCharFormat();
    m_verbatimFormat.setForeground(text);
    if (!m_customPanel.isEmpty())
        m_verbatimFormat.setBackground(QColor(m_customPanel));

    m_braceFormat = QTextCharFormat();
    m_braceFormat.setForeground(muted);

    m_errorLine = QColor(m_darkMode ? QStringLiteral("#ff5f4a") : QStringLiteral("#d63a2b"));
    m_errorLine.setAlphaF(m_darkMode ? 0.2f : 0.14f);
    m_warningLine = QColor(m_darkMode ? QStringLiteral("#ffc27a") : QStringLiteral("#c98a1b"));
    m_warningLine.setAlphaF(m_darkMode ? 0.12f : 0.12f);

    m_searchFormat = QTextCharFormat();
    m_searchFormat.setBackground(m_darkMode ? QColor(QStringLiteral("#725b18"))
                                            : QColor(QStringLiteral("#ffe58a")));
    m_currentSearchFormat = QTextCharFormat();
    m_currentSearchFormat.setBackground(m_darkMode ? QColor(QStringLiteral("#b36b20"))
                                                   : QColor(QStringLiteral("#ffad42")));
}

QTextCharFormat LatexHighlighter::formatFor(Kind kind) const {
    switch (kind) {
    case Kind::Command: return m_commandFormat;
    case Kind::Environment: return m_environmentFormat;
    case Kind::Comment: return m_commentFormat;
    case Kind::Math: return m_mathFormat;
    case Kind::MathDelimiter: return m_mathDelimiterFormat;
    case Kind::Heading: return m_headingFormat;
    case Kind::Bold: return m_boldFormat;
    case Kind::Italic: return m_italicFormat;
    case Kind::Verbatim: return m_verbatimFormat;
    case Kind::Brace: return m_braceFormat;
    }
    return {};
}

void LatexHighlighter::highlightBlock(const QString &text) {
    // What the line above left open, math or verbatim, rides into this one,
    // and Qt rehighlights the lines below when what this one leaves changes.
    int state = previousBlockState();
    const QList<Token> found = tokens(text, state);
    for (const Token &token : found)
        setFormat(token.start, token.length, formatFor(token.kind));
    setCurrentBlockState(state);
    highlightIssue(text);
    highlightSearch(text);
}

void LatexHighlighter::highlightIssue(const QString &text) {
    const auto issue = m_issueLines.constFind(currentBlock().blockNumber() + 1);
    if (issue == m_issueLines.cend() || text.isEmpty())
        return;
    const QColor tint = issue.value() ? m_errorLine : m_warningLine;
    for (int i = 0; i < text.size(); ++i) {
        QTextCharFormat format = this->format(i);
        format.setBackground(tint);
        setFormat(i, 1, format);
    }
}

namespace {

// Each UTF-16 unit case-folded and, for Latin and Greek letters, stripped of
// its canonical diacritics: 'Ț' becomes 't'. Other scripts keep their marks,
// since there they tell letters apart (и and й, か and が), and Hangul
// syllables would fold to their first jamo. Surrogates map to themselves here
// and are folded in pairs by searchFolded.
const char16_t *searchFoldTable() {
    static const std::vector<char16_t> table = [] {
        std::vector<char16_t> folded(0x10000);
        for (int unit = 0; unit < 0x10000; ++unit) {
            const QChar original{char16_t(unit)};
            if (original.isSurrogate()) {
                folded[unit] = char16_t(unit);
                continue;
            }
            const QChar caseFolded = original.toCaseFolded();
            QChar base = caseFolded;
            while (base.decompositionTag() == QChar::Canonical) {
                const QChar next = base.decomposition().at(0);
                if (next.isSurrogate())
                    break;
                base = next.toCaseFolded();
            }
            const bool strips = base.script() == QChar::Script_Latin
                || base.script() == QChar::Script_Greek;
            folded[unit] = strips ? base.unicode() : caseFolded.unicode();
        }
        // A stroke or a missing dot is part of the letter, not a mark on it,
        // so these have no decomposition to strip.
        const std::pair<char16_t, char16_t> plain[] = {
            {u'\u0142', u'l'}, {u'\u0111', u'd'}, {u'\u00f8', u'o'},
            {u'\u0127', u'h'}, {u'\u0131', u'i'}};
        for (char16_t &unit : folded) {
            for (const auto &[from, to] : plain) {
                if (unit == from)
                    unit = to;
            }
        }
        return folded;
    }();
    return table.data();
}

// Romanian is written with ș and ț but much text has the older ş and ţ.
QChar commaBelow(QChar c) {
    if (c == QChar(0x015F))
        return QChar(0x0219);
    if (c == QChar(0x0163))
        return QChar(0x021B);
    return c;
}

// The text folded unit by unit through the table, folding surrogate pairs as
// the single letter each pair encodes, which stays a pair: 𐐀 becomes 𐐨.
QString searchFolded(const QString &text) {
    const char16_t *fold = searchFoldTable();
    const qsizetype size = text.size();
    QString folded(size, Qt::Uninitialized);
    const QChar *source = text.constData();
    QChar *target = folded.data();
    for (qsizetype i = 0; i < size; ++i) {
        const char16_t unit = source[i].unicode();
        if (QChar::isHighSurrogate(unit) && i + 1 < size && source[i + 1].isLowSurrogate()) {
            const char32_t caseFolded = QChar::toCaseFolded(
                QChar::surrogateToUcs4(unit, source[i + 1].unicode()));
            if (QChar::requiresSurrogates(caseFolded)) {
                target[i] = QChar(QChar::highSurrogate(caseFolded));
                target[i + 1] = QChar(QChar::lowSurrogate(caseFolded));
                ++i;
                continue;
            }
        }
        target[i] = QChar(fold[unit]);
    }
    return folded;
}

} // namespace

LatexHighlighter::SearchPattern LatexHighlighter::buildSearchPattern(const QString &query) {
    SearchPattern pattern;
    pattern.length = query.size();
    if (pattern.length == 0)
        return pattern;

    pattern.foldedQuery = searchFolded(query);
    // The query's accented letters, case-folded, which the text must match
    // as written rather than folded.
    for (qsizetype i = 0; i < pattern.length; ++i) {
        const QChar unit = query.at(i);
        const QChar caseFolded = unit.toCaseFolded();
        if (!unit.isSurrogate() && pattern.foldedQuery.at(i) != caseFolded)
            pattern.exact.append({i, commaBelow(caseFolded)});
    }
    return pattern;
}

QList<int> LatexHighlighter::findMatches(const QString &text, const SearchPattern &pattern) {
    QList<int> matches;
    if (pattern.length == 0 || text.size() < pattern.length)
        return matches;

    const QString foldedText = searchFolded(text);

    qsizetype from = 0;
    while ((from = foldedText.indexOf(pattern.foldedQuery, from)) >= 0) {
        const bool accentsMatch = std::all_of(
            pattern.exact.cbegin(), pattern.exact.cend(), [&](const auto &letter) {
                return commaBelow(text.at(from + letter.first).toCaseFolded()) == letter.second;
            });
        if (accentsMatch) {
            matches.append(int(from));
            from += pattern.length;
        } else {
            ++from;
        }
    }
    return matches;
}

QList<int> LatexHighlighter::findMatches(const QString &text, const QString &query) {
    if (query.isEmpty() || text.size() < query.size())
        return {};
    return findMatches(text, buildSearchPattern(query));
}

void LatexHighlighter::highlightSearch(const QString &text) {
    if (m_searchPattern.length == 0 || text.size() < m_searchPattern.length)
        return;

    const int length = m_searchQuery.length();
    for (const int from : findMatches(text, m_searchPattern)) {
        const int documentStart = currentBlock().position() + from;
        const QBrush background = documentStart == m_currentMatchStart
            ? m_currentSearchFormat.background()
            : m_searchFormat.background();
        for (int i = from; i < from + length; ++i) {
            QTextCharFormat format = this->format(i);
            format.setBackground(background);
            setFormat(i, 1, format);
        }
    }
}
