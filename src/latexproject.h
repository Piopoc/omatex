#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

// What a LaTeX project can complete: the labels for \ref, the entries of
// its .bib files and \bibitems for \cite, the environments for \begin, and
// its files for \input and \includegraphics. The scanning functions are
// pure, so they are tested on strings; the index reads the project from
// disk and keeps what it read until a file changes.
class LatexProject {
public:
    struct Entry {
        QString key;
        QString detail;
        bool operator==(const Entry &other) const {
            return key == other.key && detail == other.detail;
        }
    };

    // The argument the caret is in, from the text of its line before it:
    // kind is label, citation, environment, input or graphic, start where
    // the word being completed begins (after the last comma in a list of
    // keys), and query what of it is typed. Empty kind outside any.
    struct Context {
        QString kind;
        int start = -1;
        QString query;
    };
    static Context contextAt(const QString &lineBeforeCaret);

    static QList<Entry> labels(const QString &text, const QString &fileName);
    static QList<Entry> bibEntries(const QString &bib);
    static QList<Entry> bibItems(const QString &text);
    // Those the document defines with \newenvironment, or uses.
    static QStringList environments(const QString &text);
    static QStringList commonEnvironments();
    // Where in the document the caret is, for the tips: preamble, math,
    // list, table, figure or text. textBefore is the document up to it.
    static QString placeAt(const QString &textBefore, bool inMath);

    // A sectioning command (level 0 part … 6 subparagraph) or an \input
    // of another file, in the order the text has them.
    struct OutlineItem {
        int level = -1;  // -1 for an input
        QString title;   // or the input's name as written
        int line = 0;
    };
    static QList<OutlineItem> outlineItems(const QString &text);
    // "Ring $R$ and \emph{ideals}" → "Ring $R$ and ideals".
    static QString plainTitle(const QString &title);

    // What can fold: an environment hides the lines between its \begin and
    // \end, a section those up to the next one as high or higher. Lines
    // count from 1; a fold shows `start` and hides start + 1 … end.
    struct FoldRange {
        int start = 0;
        int end = 0;
        QString kind;  // "environment" or "section"
    };
    static QList<FoldRange> foldRanges(const QString &text);
    // Matches first by prefix, then anywhere, case ignored; each as
    // {label, note} for the completion menu.
    static QVariantList filter(const QList<Entry> &entries, const QString &query, int limit = 60);

    // Reads every .tex and .bib below the folder (hidden folders skipped),
    // again only for files that changed since the last time.
    void scan(const QString &folder);
    // A file's text as the editor has it, which may be ahead of the disk.
    void setLiveText(const QString &path, const QString &text);
    QList<Entry> entries(const QString &kind) const;

private:
    struct File {
        QDateTime modified;
        QList<Entry> labels;
        QList<Entry> citations;
        QStringList environments;
    };
    static File parse(const QString &path, const QString &text);

    QString m_folder;
    QHash<QString, File> m_files;
    QString m_livePath;
    File m_live;
    QStringList m_inputs;
    QStringList m_graphics;
};
