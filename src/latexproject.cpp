#include "latexproject.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace {

// Where a comment starts on a line: a % that no backslash escapes.
qsizetype commentStart(const QString &line) {
    for (qsizetype i = 0; i < line.size(); ++i) {
        if (line.at(i) == QLatin1Char('\\')) {
            ++i;
            continue;
        }
        if (line.at(i) == QLatin1Char('%'))
            return i;
    }
    return -1;
}

QString withoutComments(const QString &text) {
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines) {
        const qsizetype comment = commentStart(line);
        if (comment >= 0)
            line.truncate(comment);
    }
    return lines.join(QLatin1Char('\n'));
}

QString kindOf(const QString &command) {
    static const QSet<QString> labels{
        QStringLiteral("ref"),      QStringLiteral("eqref"),     QStringLiteral("pageref"),
        QStringLiteral("autoref"),  QStringLiteral("Autoref"),   QStringLiteral("cref"),
        QStringLiteral("Cref"),     QStringLiteral("crefrange"), QStringLiteral("cpageref"),
        QStringLiteral("nameref"),  QStringLiteral("vref"),      QStringLiteral("Vref"),
        QStringLiteral("labelcref"), QStringLiteral("subref")};
    static const QSet<QString> environments{QStringLiteral("begin"), QStringLiteral("end")};
    static const QSet<QString> inputs{QStringLiteral("input"), QStringLiteral("include"),
                                      QStringLiteral("subfile"), QStringLiteral("includeonly")};
    if (labels.contains(command))
        return QStringLiteral("label");
    // \cite and its natbib and biblatex kin: citep, Textcite, footcite…
    static const QRegularExpression cite(QStringLiteral("^(?:[a-zA-Z]*cite[a-zA-Z]*|nocite)$"));
    if (cite.match(command).hasMatch())
        return QStringLiteral("citation");
    if (environments.contains(command))
        return QStringLiteral("environment");
    if (inputs.contains(command))
        return QStringLiteral("input");
    if (command == QLatin1String("includegraphics"))
        return QStringLiteral("graphic");
    return {};
}

// A field's value in a .bib entry, from just past its "=": {…} with braces
// nested inside, "…", or a bare word or number.
QString fieldValue(const QString &body, qsizetype at) {
    while (at < body.size() && body.at(at).isSpace())
        ++at;
    if (at >= body.size())
        return {};
    QString value;
    const QChar open = body.at(at);
    if (open == QLatin1Char('{') || open == QLatin1Char('"')) {
        int depth = 0;
        for (qsizetype i = at; i < body.size(); ++i) {
            const QChar c = body.at(i);
            if (c == QLatin1Char('{')) {
                ++depth;
            } else if (c == QLatin1Char('}')) {
                --depth;
                if (depth == 0 && open == QLatin1Char('{'))
                    break;
            } else if (c == QLatin1Char('"') && i > at && depth == 0) {
                break;
            }
            if (i > at)
                value += c;
        }
    } else {
        for (qsizetype i = at; i < body.size() && (body.at(i).isLetterOrNumber()); ++i)
            value += body.at(i);
    }
    value.remove(QLatin1Char('{'));
    value.remove(QLatin1Char('}'));
    return value.simplified();
}

QString bibField(const QString &body, const QString &name) {
    const QRegularExpression field(QStringLiteral("(?:^|[,\\s])%1\\s*=").arg(name),
                                   QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = field.match(body);
    return match.hasMatch() ? fieldValue(body, match.capturedEnd()) : QString();
}

// "Knuth" from "Knuth, Donald E. and Lamport, Leslie" or "Donald Knuth".
QString firstSurname(const QString &authors) {
    const QString first = authors.section(QStringLiteral(" and "), 0, 0).trimmed();
    if (first.contains(QLatin1Char(',')))
        return first.section(QLatin1Char(','), 0, 0).trimmed();
    return first.section(QLatin1Char(' '), -1).trimmed();
}

} // namespace

LatexProject::Context LatexProject::contextAt(const QString &lineBeforeCaret) {
    if (commentStart(lineBeforeCaret) >= 0)
        return {};
    static const QRegularExpression argument(
        QStringLiteral("\\\\([A-Za-z]+)\\*?(?:\\[[^\\]]*\\])*\\{([^{}\\\\]*)$"));
    const QRegularExpressionMatch match = argument.match(lineBeforeCaret);
    if (!match.hasMatch())
        return {};
    Context context;
    context.kind = kindOf(match.captured(1));
    if (context.kind.isEmpty())
        return {};
    const QString typed = match.captured(2);
    int start = int(match.capturedStart(2));
    QString query = typed;
    if (context.kind == QLatin1String("label") || context.kind == QLatin1String("citation")) {
        // \cite{knuth, lamp|}: only the key after the last comma.
        const qsizetype comma = typed.lastIndexOf(QLatin1Char(','));
        if (comma >= 0) {
            start += int(comma) + 1;
            query = typed.mid(comma + 1);
        }
        while (!query.isEmpty() && query.at(0).isSpace()) {
            query.remove(0, 1);
            ++start;
        }
    } else if (context.kind == QLatin1String("environment")) {
        static const QRegularExpression name(QStringLiteral("^[A-Za-z*]*$"));
        if (!name.match(query).hasMatch())
            return {};
    }
    context.start = start;
    context.query = query;
    return context;
}

QList<LatexProject::Entry> LatexProject::labels(const QString &text, const QString &fileName) {
    static const QRegularExpression label(QStringLiteral("\\\\label\\{([^}]+)\\}"));
    QList<Entry> found;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (qsizetype n = 0; n < lines.size(); ++n) {
        QString line = lines.at(n);
        const qsizetype comment = commentStart(line);
        if (comment >= 0)
            line.truncate(comment);
        auto matches = label.globalMatch(line);
        while (matches.hasNext()) {
            found.append({matches.next().captured(1).trimmed(),
                          QStringLiteral("%1:%2").arg(fileName).arg(n + 1)});
        }
    }
    return found;
}

QList<LatexProject::Entry> LatexProject::bibEntries(const QString &bib) {
    static const QRegularExpression entry(
        QStringLiteral("@\\s*([A-Za-z]+)\\s*[{(]\\s*([^,\\s{}()]+)\\s*,"));
    QList<Entry> found;
    QList<QRegularExpressionMatch> matches;
    auto all = entry.globalMatch(bib);
    while (all.hasNext())
        matches.append(all.next());
    for (qsizetype i = 0; i < matches.size(); ++i) {
        const QRegularExpressionMatch &match = matches.at(i);
        const QString type = match.captured(1).toLower();
        if (type == QLatin1String("comment") || type == QLatin1String("string")
                || type == QLatin1String("preamble"))
            continue;
        const qsizetype end = i + 1 < matches.size() ? matches.at(i + 1).capturedStart() : bib.size();
        const QString body = bib.mid(match.capturedEnd(), end - match.capturedEnd());

        QString who = bibField(body, QStringLiteral("author"));
        if (who.isEmpty())
            who = bibField(body, QStringLiteral("editor"));
        QString year = bibField(body, QStringLiteral("year"));
        if (year.isEmpty())
            year = bibField(body, QStringLiteral("date")).left(4);
        QString title = bibField(body, QStringLiteral("title"));
        if (title.size() > 70)
            title = title.left(68) + QStringLiteral("…");

        QStringList byline;
        if (!who.isEmpty())
            byline << firstSurname(who);
        if (!year.isEmpty())
            byline << year;
        QString detail = byline.join(QLatin1Char(' '));
        if (!title.isEmpty())
            detail += (detail.isEmpty() ? QString() : QStringLiteral(" — ")) + title;
        found.append({match.captured(2), detail});
    }
    return found;
}

QList<LatexProject::Entry> LatexProject::bibItems(const QString &text) {
    static const QRegularExpression item(QStringLiteral("\\\\bibitem(?:\\[[^\\]]*\\])?\\{([^}]+)\\}"));
    QList<Entry> found;
    auto matches = item.globalMatch(withoutComments(text));
    while (matches.hasNext())
        found.append({matches.next().captured(1).trimmed(), QStringLiteral("\\bibitem")});
    return found;
}

QStringList LatexProject::environments(const QString &text) {
    static const QRegularExpression defined(
        QStringLiteral("\\\\(?:(?:re)?newenvironment|newtheorem|declaretheorem)\\*?\\{([A-Za-z*]+)\\}"));
    static const QRegularExpression used(QStringLiteral("\\\\begin\\{([A-Za-z*]+)\\}"));
    const QString code = withoutComments(text);
    QStringList found;
    for (const QRegularExpression *pattern : {&defined, &used}) {
        auto matches = pattern->globalMatch(code);
        while (matches.hasNext()) {
            const QString name = matches.next().captured(1);
            if (!found.contains(name))
                found << name;
        }
    }
    return found;
}

QStringList LatexProject::commonEnvironments() {
    return {QStringLiteral("abstract"),    QStringLiteral("align"),       QStringLiteral("align*"),
            QStringLiteral("array"),       QStringLiteral("bmatrix"),     QStringLiteral("cases"),
            QStringLiteral("center"),      QStringLiteral("corollary"),   QStringLiteral("definition"),
            QStringLiteral("description"), QStringLiteral("document"),    QStringLiteral("enumerate"),
            QStringLiteral("equation"),    QStringLiteral("equation*"),   QStringLiteral("figure"),
            QStringLiteral("flushleft"),   QStringLiteral("flushright"),  QStringLiteral("frame"),
            QStringLiteral("gather"),      QStringLiteral("gather*"),     QStringLiteral("itemize"),
            QStringLiteral("lemma"),       QStringLiteral("lstlisting"),  QStringLiteral("minipage"),
            QStringLiteral("multline"),    QStringLiteral("pmatrix"),     QStringLiteral("proof"),
            QStringLiteral("proposition"), QStringLiteral("quote"),       QStringLiteral("remark"),
            QStringLiteral("split"),       QStringLiteral("subfigure"),   QStringLiteral("tabular"),
            QStringLiteral("table"),       QStringLiteral("theorem"),     QStringLiteral("thebibliography"),
            QStringLiteral("tikzpicture"), QStringLiteral("verbatim")};
}

QString LatexProject::placeAt(const QString &textBefore, bool inMath) {
    const QString code = withoutComments(textBefore);
    if (code.contains(QLatin1String("\\documentclass")) && !code.contains(QLatin1String("\\begin{document}")))
        return QStringLiteral("preamble");
    if (inMath)
        return QStringLiteral("math");
    // The environments still open at the caret, innermost last.
    static const QRegularExpression edge(QStringLiteral("\\\\(begin|end)\\{([A-Za-z*]+)\\}"));
    QStringList open;
    auto matches = edge.globalMatch(code);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        if (match.captured(1) == QLatin1String("begin")) {
            open << match.captured(2);
        } else {
            const qsizetype at = open.lastIndexOf(match.captured(2));
            if (at >= 0)
                open = open.mid(0, at);
        }
    }
    static const QHash<QString, QString> places{
        {QStringLiteral("itemize"), QStringLiteral("list")},
        {QStringLiteral("enumerate"), QStringLiteral("list")},
        {QStringLiteral("description"), QStringLiteral("list")},
        {QStringLiteral("tabular"), QStringLiteral("table")},
        {QStringLiteral("tabular*"), QStringLiteral("table")},
        {QStringLiteral("tabularx"), QStringLiteral("table")},
        {QStringLiteral("longtable"), QStringLiteral("table")},
        {QStringLiteral("table"), QStringLiteral("table")},
        {QStringLiteral("figure"), QStringLiteral("figure")},
        {QStringLiteral("figure*"), QStringLiteral("figure")},
        {QStringLiteral("subfigure"), QStringLiteral("figure")},
        {QStringLiteral("wrapfigure"), QStringLiteral("figure")}};
    for (auto it = open.crbegin(); it != open.crend(); ++it) {
        const QString place = places.value(*it);
        if (!place.isEmpty())
            return place;
    }
    return QStringLiteral("text");
}

QVariantList LatexProject::filter(const QList<Entry> &entries, const QString &query, int limit) {
    QList<const Entry *> starting;
    QList<const Entry *> containing;
    QSet<QString> seen;
    for (const Entry &entry : entries) {
        if (seen.contains(entry.key))
            continue;
        seen.insert(entry.key);
        if (entry.key.startsWith(query, Qt::CaseInsensitive))
            starting.append(&entry);
        else if (entry.key.contains(query, Qt::CaseInsensitive))
            containing.append(&entry);
    }
    QVariantList result;
    for (const QList<const Entry *> *group : {&starting, &containing}) {
        for (const Entry *entry : *group) {
            if (result.size() >= limit)
                return result;
            result.append(QVariantMap{{QStringLiteral("label"), entry->key},
                                      {QStringLiteral("note"), entry->detail}});
        }
    }
    return result;
}

LatexProject::File LatexProject::parse(const QString &path, const QString &text) {
    File file;
    if (path.endsWith(QLatin1String(".bib"), Qt::CaseInsensitive)) {
        file.citations = bibEntries(text);
        return file;
    }
    file.labels = labels(text, QFileInfo(path).fileName());
    file.citations = bibItems(text);
    file.environments = environments(text);
    return file;
}

void LatexProject::scan(const QString &folder) {
    if (folder != m_folder) {
        m_folder = folder;
        m_files.clear();
    }
    m_inputs.clear();
    m_graphics.clear();
    if (folder.isEmpty())
        return;

    static const QStringList pictures{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                      QStringLiteral("pdf"), QStringLiteral("eps"), QStringLiteral("svg")};
    const QDir root(folder);
    QSet<QString> present;
    QSet<QString> sources;
    QStringList candidates;
    int visited = 0;
    QDirIterator it(folder, QDir::Files, QDirIterator::Subdirectories);
    // A home folder opened by mistake should not stall the editor.
    while (it.hasNext() && ++visited < 3000) {
        const QString path = it.next();
        const QString relative = root.relativeFilePath(path);
        if (relative.startsWith(QLatin1Char('.')) || relative.contains(QLatin1String("/.")))
            continue;
        const QString suffix = it.fileInfo().suffix().toLower();
        if (suffix == QLatin1String("tex") || suffix == QLatin1String("bib")) {
            present.insert(path);
            const QDateTime modified = it.fileInfo().lastModified();
            auto cached = m_files.find(path);
            if (cached == m_files.end() || cached->modified != modified) {
                QFile source(path);
                if (source.open(QIODevice::ReadOnly) && source.size() < (4 << 20)) {
                    File parsed = parse(path, QString::fromUtf8(source.readAll()));
                    parsed.modified = modified;
                    m_files.insert(path, parsed);
                }
            }
            if (suffix == QLatin1String("tex")) {
                m_inputs << relative.chopped(4);
                sources.insert(relative.chopped(4));
            }
        } else if (pictures.contains(suffix)) {
            candidates << relative;
        }
    }
    for (auto it = m_files.begin(); it != m_files.end();) {
        if (present.contains(it.key()))
            ++it;
        else
            it = m_files.erase(it);
    }
    // main.pdf is the build's own output, not a picture to include.
    for (const QString &picture : std::as_const(candidates)) {
        const QString base = picture.left(picture.lastIndexOf(QLatin1Char('.')));
        if (!(picture.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive) && sources.contains(base)))
            m_graphics << picture;
    }
    m_inputs.sort(Qt::CaseInsensitive);
    m_graphics.sort(Qt::CaseInsensitive);
}

void LatexProject::setLiveText(const QString &path, const QString &text) {
    m_livePath = path;
    // An unsaved document has no path, but its labels count all the same.
    m_live = parse(path, text);
}

QList<LatexProject::Entry> LatexProject::entries(const QString &kind) const {
    QList<Entry> result;
    // The file in the editor as it is now, then the rest as saved.
    const auto collect = [&](const File &file) {
        if (kind == QLatin1String("label"))
            result += file.labels;
        else if (kind == QLatin1String("citation"))
            result += file.citations;
    };
    if (kind == QLatin1String("label") || kind == QLatin1String("citation")) {
        collect(m_live);
        QStringList paths = m_files.keys();
        paths.sort();
        for (const QString &path : std::as_const(paths)) {
            if (path != m_livePath)
                collect(m_files.value(path));
        }
        std::stable_sort(result.begin(), result.end(), [](const Entry &a, const Entry &b) {
            return a.key.compare(b.key, Qt::CaseInsensitive) < 0;
        });
        return result;
    }
    if (kind == QLatin1String("environment")) {
        // The project's own first, as it is likelier to want them.
        QStringList names = m_live.environments;
        for (const File &file : m_files)
            names += file.environments;
        const QStringList common = commonEnvironments();
        names.removeDuplicates();
        names.sort(Qt::CaseInsensitive);
        for (const QString &name : names) {
            if (!common.contains(name))
                result.append({name, QStringLiteral("project")});
        }
        for (const QString &name : common)
            result.append({name, QString()});
        return result;
    }
    const QStringList &files = kind == QLatin1String("input") ? m_inputs : m_graphics;
    for (const QString &file : files)
        result.append({file, QString()});
    return result;
}

QList<LatexProject::OutlineItem> LatexProject::outlineItems(const QString &text) {
    static const QHash<QString, int> levels{
        {QStringLiteral("part"), 0},          {QStringLiteral("chapter"), 1},
        {QStringLiteral("section"), 2},       {QStringLiteral("subsection"), 3},
        {QStringLiteral("subsubsection"), 4}, {QStringLiteral("paragraph"), 5},
        {QStringLiteral("subparagraph"), 6},  {QStringLiteral("frametitle"), 3}};
    static const QRegularExpression command(
        QStringLiteral("\\\\(part|chapter|section|subsection|subsubsection|paragraph|subparagraph|frametitle"
                       "|input|include|subfile)\\*?(?:\\[[^\\]]*\\])?\\{"));
    static const QRegularExpression verbatimBegin(QStringLiteral("\\\\begin\\{(?:verbatim|lstlisting|minted)\\*?\\}"));
    static const QRegularExpression verbatimEnd(QStringLiteral("\\\\end\\{(?:verbatim|lstlisting|minted)\\*?\\}"));
    QList<OutlineItem> items;
    const QStringList lines = text.split(QLatin1Char('\n'));
    bool verbatim = false;
    for (qsizetype n = 0; n < lines.size(); ++n) {
        QString line = lines.at(n);
        // Sections written inside verbatim are text, not structure.
        if (verbatimBegin.match(line).hasMatch())
            verbatim = true;
        if (verbatim) {
            if (verbatimEnd.match(line).hasMatch())
                verbatim = false;
            continue;
        }
        const qsizetype comment = commentStart(line);
        if (comment >= 0)
            line = line.left(comment);
        auto matches = command.globalMatch(line);
        while (matches.hasNext()) {
            const QRegularExpressionMatch match = matches.next();
            // The argument up to its matching brace, or the rest of the line.
            int depth = 1;
            qsizetype end = match.capturedEnd();
            for (; end < line.size() && depth > 0; ++end) {
                if (line.at(end) == QLatin1Char('\\')) {
                    ++end;
                    continue;
                }
                if (line.at(end) == QLatin1Char('{'))
                    ++depth;
                else if (line.at(end) == QLatin1Char('}'))
                    --depth;
            }
            QString argument = line.mid(match.capturedEnd(), end - match.capturedEnd());
            if (depth == 0)
                argument.chop(1);
            OutlineItem item;
            item.line = int(n) + 1;
            const QString name = match.captured(1);
            if (levels.contains(name)) {
                item.level = levels.value(name);
                item.title = plainTitle(argument);
            } else {
                item.title = argument.trimmed();
            }
            items.append(item);
        }
    }
    return items;
}

QString LatexProject::plainTitle(const QString &title) {
    static const QRegularExpression command(QStringLiteral("\\\\(?:[A-Za-z]+\\*?)(?=\\s*\\{)"));
    static const QRegularExpression bare(QStringLiteral("\\\\(?:label|index)\\{[^}]*\\}|\\\\(?:\\\\|newline)"));
    QString plain = title;
    plain.replace(bare, QString());
    // Inside math the commands stay, as $\alpha$ says more than "alpha".
    QString result;
    bool math = false;
    qsizetype start = 0;
    for (qsizetype i = 0; i <= plain.size(); ++i) {
        if (i == plain.size() || (plain.at(i) == QLatin1Char('$') && (i == 0 || plain.at(i - 1) != QLatin1Char('\\')))) {
            QString part = plain.mid(start, i - start);
            if (!math) {
                part.replace(command, QString());
                part.replace(QLatin1Char('{'), QString());
                part.replace(QLatin1Char('}'), QString());
                part.replace(QLatin1Char('~'), QLatin1Char(' '));
            }
            result += part;
            if (i < plain.size())
                result += QLatin1Char('$');
            math = !math;
            start = i + 1;
        }
    }
    return result.simplified();
}

QList<LatexProject::FoldRange> LatexProject::foldRanges(const QString &text) {
    static const QRegularExpression environment(QStringLiteral("\\\\(begin|end)\\{([^}]+)\\}"));
    static const QRegularExpression verbatimBegin(QStringLiteral("\\\\begin\\{(?:verbatim|lstlisting|minted)\\*?\\}"));
    static const QRegularExpression verbatimEnd(QStringLiteral("\\\\end\\{(?:verbatim|lstlisting|minted)\\*?\\}"));
    const QStringList lines = text.split(QLatin1Char('\n'));
    QList<FoldRange> ranges;
    struct Open {
        QString name;
        int line;
    };
    QList<Open> open;
    int documentEnd = int(lines.size());
    bool verbatim = false;
    for (qsizetype n = 0; n < lines.size(); ++n) {
        QString line = lines.at(n);
        const int number = int(n) + 1;
        if (verbatim) {
            // Its end still closes the verbatim environment's fold.
            if (!verbatimEnd.match(line).hasMatch())
                continue;
            verbatim = false;
        }
        const qsizetype comment = commentStart(line);
        if (comment >= 0)
            line = line.left(comment);
        auto matches = environment.globalMatch(line);
        while (matches.hasNext()) {
            const QRegularExpressionMatch match = matches.next();
            const QString name = match.captured(2);
            if (match.captured(1) == QLatin1String("begin")) {
                open.append({name, number});
                continue;
            }
            if (name == QLatin1String("document"))
                documentEnd = number - 1;
            // An \end closes the nearest \begin of its name; unclosed ones
            // inside it were mistakes, and fold nothing.
            for (qsizetype i = open.size() - 1; i >= 0; --i) {
                if (open.at(i).name != name)
                    continue;
                const int start = open.at(i).line;
                open.resize(i);
                if (number - start >= 2 && name != QLatin1String("document"))
                    ranges.append({start, number - 1, QStringLiteral("environment")});
                break;
            }
        }
        if (verbatimBegin.match(line).hasMatch() && !verbatimEnd.match(line).hasMatch())
            verbatim = true;
    }

    QList<OutlineItem> headings;
    for (const OutlineItem &item : outlineItems(text)) {
        // Frames fold as environments.
        if (item.level >= 0 && !lines.value(item.line - 1).contains(QLatin1String("\\frametitle")))
            headings.append(item);
    }
    for (qsizetype i = 0; i < headings.size(); ++i) {
        int end = documentEnd;
        for (qsizetype j = i + 1; j < headings.size(); ++j) {
            if (headings.at(j).level <= headings.at(i).level) {
                end = headings.at(j).line - 1;
                break;
            }
        }
        // Blank lines before what follows stay in sight.
        while (end > headings.at(i).line && lines.value(end - 1).trimmed().isEmpty())
            --end;
        if (end > headings.at(i).line)
            ranges.append({headings.at(i).line, end, QStringLiteral("section")});
    }
    std::sort(ranges.begin(), ranges.end(), [](const FoldRange &a, const FoldRange &b) {
        return a.start != b.start ? a.start < b.start : a.end > b.end;
    });
    return ranges;
}
