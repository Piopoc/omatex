#include "gitstatus.h"

#include <QList>
#include <QRegularExpression>

namespace GitStatus {

namespace {

// XY is the index then the work tree; "." is unchanged.
QString codeFor(QChar kind, const QString &xy) {
    if (kind == QLatin1Char('?'))
        return QStringLiteral("U");
    if (kind == QLatin1Char('u'))
        return QStringLiteral("!");
    if (xy.contains(QLatin1Char('D')))
        return QStringLiteral("D");
    if (kind == QLatin1Char('2'))
        return QStringLiteral("R");
    if (xy.at(0) == QLatin1Char('A'))
        return QStringLiteral("A");
    return QStringLiteral("M");
}

} // namespace

int urgency(const QString &code) {
    static const QString order = QStringLiteral("UARMD!");
    return int(order.indexOf(code));
}

State parse(const QByteArray &porcelain) {
    State state;
    state.isRepo = true;
    // -z ends every record with a NUL, and a rename carries its old path
    // as one more NUL-ended field.
    const QList<QByteArray> fields = porcelain.split('\0');
    for (qsizetype i = 0; i < fields.size(); ++i) {
        const QString line = QString::fromUtf8(fields.at(i));
        if (line.isEmpty())
            continue;
        if (line.startsWith(QLatin1String("# "))) {
            const QString header = line.mid(2);
            if (header.startsWith(QLatin1String("branch.head "))) {
                const QString head = header.mid(12);
                state.branch = head == QLatin1String("(detached)") ? QString() : head;
            } else if (header.startsWith(QLatin1String("branch.upstream "))) {
                state.upstream = header.mid(16);
            } else if (header.startsWith(QLatin1String("branch.ab "))) {
                static const QRegularExpression ab(QStringLiteral("^\\+(\\d+) -(\\d+)$"));
                const QRegularExpressionMatch match = ab.match(header.mid(10));
                if (match.hasMatch()) {
                    state.ahead = match.captured(1).toInt();
                    state.behind = match.captured(2).toInt();
                }
            }
            continue;
        }

        const QChar kind = line.at(0);
        if (kind == QLatin1Char('?')) {
            state.untracked++;
            state.files.insert(line.mid(2), codeFor(kind, QString()));
            continue;
        }
        if (kind == QLatin1Char('!'))
            continue;

        // The fields before the path: 8 for an ordinary change, 9 for a
        // rename (its score), 10 for a conflict.
        const int before = kind == QLatin1Char('1') ? 8 : kind == QLatin1Char('2') ? 9
                         : kind == QLatin1Char('u') ? 10 : -1;
        if (before < 0)
            continue;
        const QStringList parts = line.split(QLatin1Char(' '));
        if (parts.size() <= before)
            continue;
        const QString xy = parts.at(1);
        const QString path = parts.mid(before).join(QLatin1Char(' '));
        if (kind == QLatin1Char('2'))
            ++i;
        if (kind == QLatin1Char('u')) {
            state.conflicts++;
        } else {
            if (xy.at(0) != QLatin1Char('.'))
                state.staged++;
            if (xy.size() > 1 && xy.at(1) != QLatin1Char('.'))
                state.unstaged++;
        }
        state.files.insert(path, codeFor(kind, xy));
    }
    return state;
}

QHash<QString, QString> withFolders(const QHash<QString, QString> &files) {
    QHash<QString, QString> marked = files;
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        // An untracked folder comes as "dir/": the folder itself is the change.
        QString path = it.key();
        if (path.endsWith(QLatin1Char('/'))) {
            path.chop(1);
            marked.insert(path, it.value());
        }
        for (qsizetype slash = path.lastIndexOf(QLatin1Char('/')); slash > 0;
             slash = path.lastIndexOf(QLatin1Char('/'), slash - 1)) {
            const QString folder = path.left(slash);
            const QString current = marked.value(folder);
            if (current.isEmpty() || urgency(it.value()) > urgency(current))
                marked.insert(folder, it.value());
        }
    }
    return marked;
}

QString shellQuote(const QString &word) {
    static const QRegularExpression plain(QStringLiteral("^[A-Za-z0-9_./@%+=:,-]+$"));
    if (plain.match(word).hasMatch())
        return word;
    QString quoted = word;
    quoted.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
}

} // namespace GitStatus
