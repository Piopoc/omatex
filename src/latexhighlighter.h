#pragma once

#include <QColor>
#include <QHash>
#include <QList>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>
#include <QTextCursor>

// Colours LaTeX source: commands, environments, math, comments, and the
// arguments of sectioning and emphasis commands. Search matches paint over
// whatever is there.
class LatexHighlighter : public QSyntaxHighlighter {
    Q_OBJECT

public:
    explicit LatexHighlighter(QTextDocument *document);

    void setTheme(bool darkMode, const QString &background, const QString &foreground,
                  const QString &accent, const QString &panelBackground,
                  const QString &math = QString(), const QString &muted = QString());
    void setSearch(const QString &query, int currentMatchStart);
    void clearCurrentMatch();
    void refreshFont();
    // Lines (counted from 1) the last build complained about, true for an
    // error and false for a warning; they get a tinted background.
    void setIssueLines(const QHash<int, bool> &lines);

    enum class Kind { Command, Environment, Comment, Math, MathDelimiter, Heading,
                      Bold, Italic, Verbatim, Brace };

    struct Token {
        Kind kind;
        int start;
        int length;
        bool operator==(const Token &other) const {
            return kind == other.kind && start == other.start && length == other.length;
        }
    };

    // What a line leaves open for the next: math or a verbatim environment.
    // Stored on each block, where the backend reads it too.
    enum BlockState {
        Text = 0,
        InlineMath = 1,   // $ … $
        DisplayMath = 2,  // $$ … $$
        BracketMath = 3,  // \[ … \]
        ParenMath = 4,    // \( … \)
        // Plus the environment's index in mathEnvironments().
        MathEnvironment = 10,
        // Plus the environment's index in verbatimEnvironments().
        Verbatim = 100,
    };

    // The pieces of one line, given the state the line above left; state
    // comes back as what this line leaves for the next.
    static QList<Token> tokens(const QString &text, int &state);
    static const QStringList &mathEnvironments();
    static const QStringList &verbatimEnvironments();
    static bool isVerbatim(int state) { return state >= Verbatim; }

    // The address of the \url{…} or \href{…}{…} the position sits in.
    static QString urlAt(const QString &text, int position);

    // Where query occurs in text, ignoring case and, for the query's plain
    // Latin and Greek letters, diacritics: "tara" finds "țară". An accented
    // letter in the query matches only itself, though ş and ș, ţ and ț count
    // as one. Folding keeps one UTF-16 unit per unit, so offsets and lengths
    // are the text's own.
    static QList<int> findMatches(const QString &text, const QString &query);

protected:
    void highlightBlock(const QString &text) override;

private:
    struct SearchPattern {
        QString foldedQuery;
        QList<std::pair<qsizetype, QChar>> exact;
        qsizetype length = 0;
    };

    static SearchPattern buildSearchPattern(const QString &query);
    static QList<int> findMatches(const QString &text, const SearchPattern &pattern);

    void rebuildFormats();
    void rehighlightAll();
    void highlightSearch(const QString &text);
    void highlightIssue(const QString &text);
    QTextCharFormat formatFor(Kind kind) const;

    bool m_darkMode = true;
    QString m_customBackground;
    QString m_customForeground;
    QString m_customAccent;
    QString m_customPanel;
    QString m_customMath;
    QString m_customMuted;
    QTextCharFormat m_commandFormat;
    QTextCharFormat m_environmentFormat;
    QTextCharFormat m_commentFormat;
    QTextCharFormat m_mathFormat;
    QTextCharFormat m_mathDelimiterFormat;
    QTextCharFormat m_headingFormat;
    QTextCharFormat m_boldFormat;
    QTextCharFormat m_italicFormat;
    QTextCharFormat m_verbatimFormat;
    QTextCharFormat m_braceFormat;
    QString m_searchQuery;
    SearchPattern m_searchPattern;
    int m_currentMatchStart = -1;
    // Moves with edits, so it still finds the block the current match was
    // painted in after text above it changes.
    QTextCursor m_currentMatch;
    QHash<int, bool> m_issueLines;
    QColor m_errorLine;
    QColor m_warningLine;
    QTextCharFormat m_searchFormat;
    QTextCharFormat m_currentSearchFormat;
};
