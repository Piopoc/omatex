#include "latexbuild.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSettings>
#include <QStandardPaths>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>

namespace {

QString readText(const QString &path, qint64 limit = 1 << 20) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.read(limit));
}

// The text with comments taken out, so a commented-out \documentclass or
// \usepackage does not count.
QString withoutComments(const QString &text) {
    static const QRegularExpression comment(QStringLiteral("(?<!\\\\)%[^\\n]*"));
    QString stripped = text;
    stripped.remove(comment);
    return stripped;
}

bool hasDocumentClass(const QString &text) {
    return withoutComments(text).contains(QLatin1String("\\documentclass"));
}

// "% !TEX key = value" in the first lines, as TeXShop, TeXstudio and VS Code
// read it.
QString magicComment(const QString &text, const QString &key) {
    const QRegularExpression line(
        QStringLiteral("^\\s*%\\s*!T[eE]X\\s+(?:TS-)?%1\\s*=\\s*(.+?)\\s*$").arg(key),
        QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = line.match(text.left(4000));
    return match.hasMatch() ? match.captured(1) : QString();
}

} // namespace

LatexBuild::LatexBuild(QObject *parent)
    : QObject(parent) {
    m_delay.setSingleShot(true);
    m_delay.setInterval(600);
    connect(&m_delay, &QTimer::timeout, this, &LatexBuild::compile);
}

LatexBuild::~LatexBuild() {
    if (m_check) {
        m_check->disconnect(this);
        m_check->kill();
        m_check->waitForFinished(1000);
    }
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(1000);
    }
}

QUrl LatexBuild::pdfUrl() const {
    if (m_mainFile.isEmpty())
        return {};
    const QFileInfo main(m_mainFile);
    const QString pdf = main.absolutePath() + QLatin1Char('/') + main.completeBaseName()
        + QStringLiteral(".pdf");
    return QFileInfo::exists(pdf) ? QUrl::fromLocalFile(pdf) : QUrl();
}

namespace {
const QString chosenSetting = QStringLiteral("build/mainFiles");
const QString engineSetting = QStringLiteral("build/engines");
}

QVariantMap LatexBuild::chosenMainFiles() const {
    return QSettings().value(chosenSetting).toMap();
}

QString LatexBuild::chosenMainFor(const QString &path, const QVariantMap &chosen) {
    QDir dir = QFileInfo(path).absoluteDir();
    for (int depth = 0; depth < 32; ++depth) {
        const QString file = chosen.value(QDir::cleanPath(dir.absolutePath())).toString();
        if (!file.isEmpty() && QFileInfo::exists(file))
            return file;
        if (!dir.cdUp())
            break;
    }
    return {};
}

QString LatexBuild::mainFileFor(const QString &path, const QVariantMap &chosen) {
    const QString text = readText(path);
    if (magicComment(text, QStringLiteral("root")).isEmpty() && !hasDocumentClass(text)) {
        const QString file = chosenMainFor(path, chosen);
        if (!file.isEmpty())
            return QDir::cleanPath(file);
    }
    return findMainFile(path);
}

void LatexBuild::chooseMainFile(const QString &path) {
    if (path.isEmpty())
        return;
    QVariantMap chosen = chosenMainFiles();
    const QString file = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const QString folder = QDir::cleanPath(QFileInfo(path).absolutePath());
    if (chosen.value(folder).toString() == file)
        chosen.remove(folder);
    else
        chosen.insert(folder, file);
    QSettings().setValue(chosenSetting, chosen);
    const QString source = m_sourceFile;
    m_sourceFile.clear();
    m_mainFile.clear();
    setSourceFile(source);
    if (m_mainFile.isEmpty())
        emit mainFileChanged();
    request();
}

QString LatexBuild::engineChoice() const {
    const QString chosen = QSettings().value(engineSetting).toMap().value(m_mainFile).toString();
    return chosen.isEmpty() ? QStringLiteral("auto") : chosen;
}

QString LatexBuild::detectedEngine() const {
    return m_mainFile.isEmpty() ? QStringLiteral("pdflatex") : engineFor(readText(m_mainFile));
}

void LatexBuild::chooseEngine(const QString &engine) {
    if (m_mainFile.isEmpty() || engine == engineChoice())
        return;
    QVariantMap engines = QSettings().value(engineSetting).toMap();
    if (engine == QLatin1String("pdflatex") || engine == QLatin1String("xelatex")
            || engine == QLatin1String("lualatex"))
        engines.insert(m_mainFile, engine);
    else
        engines.remove(m_mainFile);
    QSettings().setValue(engineSetting, engines);
    emit engineChanged();
    // Another engine writes other auxiliary files; start clean.
    compileFromScratch();
}

void LatexBuild::compileFromScratch() {
    m_clean = true;
    compile();
}

void LatexBuild::setSourceFile(const QString &path) {
    m_sourceFile = path;
    const QString main = path.isEmpty() ? QString() : mainFileFor(path, chosenMainFiles());
    if (main == m_mainFile)
        return;
    m_mainFile = main;
    m_errors.clear();
    m_issues.clear();
    emit mainFileChanged();
    emit engineChanged();
    emit pdfChanged();
    setState(QStringLiteral("idle"));
}

void LatexBuild::request() {
    if (!m_sourceFile.isEmpty())
        m_delay.start();
}

void LatexBuild::compile() {
    m_delay.stop();
    if (m_sourceFile.isEmpty())
        return;
    if (m_process) {
        // Stopping latexmk halfway can leave its records out of step with
        // the files, so the change waits for the next build instead.
        m_again = true;
        return;
    }

    // A "% !TEX root" line added since opening, or a new main file, counts.
    const QString main = mainFileFor(m_sourceFile, chosenMainFiles());
    if (main != m_mainFile) {
        m_mainFile = main;
        emit mainFileChanged();
        emit engineChanged();
    }
    const QFileInfo info(m_mainFile);
    const QString chosen = engineChoice();
    m_engine = chosen == QLatin1String("auto") ? engineFor(readText(m_mainFile)) : chosen;
    if (m_clean) {
        m_clean = false;
        QDir(info.absoluteDir().filePath(QStringLiteral(".omatex"))).removeRecursively();
    }

    auto *process = new QProcess(this);
    m_process = process;
    process->setWorkingDirectory(info.absolutePath());
    process->setProcessChannelMode(QProcess::MergedChannels);
    // An unwrapped log keeps each message, and each file path, on one line.
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("max_print_line"), QStringLiteral("10000"));
    process->setProcessEnvironment(environment);
    connect(process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        finish(exitCode, status != QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(-1, true);
    });
    if (m_check) {
        // Advice on the sources as they were; a new build brings its own.
        m_check->disconnect(this);
        m_check->kill();
        m_check->deleteLater();
    }
    m_startedAt = QDateTime::currentMSecsSinceEpoch();
    setState(QStringLiteral("running"));
    process->start(QStringLiteral("latexmk"), arguments(m_engine, info.fileName()));
}

void LatexBuild::finish(int exitCode, bool crashed) {
    QProcess *process = m_process;
    m_process = nullptr;
    const QString output = process ? QString::fromUtf8(process->readAll()) : QString();
    if (process)
        process->deleteLater();

    const QFileInfo main(m_mainFile);
    const QString directory = main.absolutePath();
    const QString log = readText(directory + QStringLiteral("/.omatex/") + main.completeBaseName()
                                 + QStringLiteral(".log"), 8 << 20);
    m_issues = parseLog(log, directory, m_mainFile);
    m_errors.clear();
    for (const QVariant &issue : std::as_const(m_issues)) {
        if (issue.toMap().value(QStringLiteral("severity")) == QLatin1String("error"))
            m_errors.append(issue);
    }
    if (m_errors.isEmpty() && (crashed || exitCode != 0)) {
        // latexmk itself failed: missing, or stopped before TeX could say why.
        const QString reason = exitCode == -1
            ? tr("latexmk could not be started; is TeX Live installed?")
            : output.trimmed().section(QLatin1Char('\n'), -1);
        const QVariantMap failure{{QStringLiteral("file"), m_mainFile},
                                  {QStringLiteral("line"), 0},
                                  {QStringLiteral("message"), reason},
                                  {QStringLiteral("severity"), QStringLiteral("error")}};
        m_errors.append(failure);
        m_issues.prepend(failure);
    }

    const QUrl pdf = pdfUrl();
    if (pdf.isValid() && QFileInfo(pdf.toLocalFile()).lastModified().toMSecsSinceEpoch() >= m_startedAt - 1000) {
        ++m_pdfRevision;
        emit pdfChanged();
    }
    setState(m_errors.isEmpty() ? QStringLiteral("succeeded") : QStringLiteral("failed"));

    if (m_again) {
        m_again = false;
        compile();
    } else {
        startCheck();
    }
}

void LatexBuild::setState(const QString &state) {
    m_state = state;
    emit stateChanged();
}

QString LatexBuild::findMainFile(const QString &path) {
    const QFileInfo source(path);
    const QString text = readText(path);

    const QString root = magicComment(text, QStringLiteral("root"));
    if (!root.isEmpty()) {
        const QString named = QDir(source.absolutePath()).absoluteFilePath(root);
        if (QFileInfo::exists(named))
            return QDir::cleanPath(named);
    }
    if (hasDocumentClass(text))
        return source.absoluteFilePath();

    // A chapter, most often in the main file's folder or a folder below it.
    QStringList candidates;
    QStringList including;
    for (const QString &folder : {source.absolutePath(), source.dir().absoluteFilePath(QStringLiteral(".."))}) {
        const QDir dir(folder);
        const QStringList files = dir.entryList({QStringLiteral("*.tex")}, QDir::Files, QDir::Name);
        for (const QString &name : files) {
            const QString candidate = QDir::cleanPath(dir.absoluteFilePath(name));
            if (candidate == source.absoluteFilePath())
                continue;
            const QString candidateText = readText(candidate);
            if (!hasDocumentClass(candidateText))
                continue;
            candidates << candidate;
            // \input{chapters/one} names it relative to the main file's
            // folder, often without ".tex".
            QString relative = dir.relativeFilePath(source.absoluteFilePath());
            if (relative.endsWith(QLatin1String(".tex")))
                relative.chop(4);
            if (withoutComments(candidateText).contains(relative))
                including << candidate;
        }
        if (!including.isEmpty())
            return including.first();
        if (candidates.size() == 1)
            return candidates.first();
        candidates.clear();
    }
    return source.absoluteFilePath();
}

QString LatexBuild::engineFor(const QString &mainText) {
    const QString named = magicComment(mainText, QStringLiteral("program")).toLower();
    if (named == QLatin1String("xelatex") || named == QLatin1String("lualatex")
            || named == QLatin1String("pdflatex"))
        return named;
    static const QRegularExpression unicodePackage(
        QStringLiteral("\\\\usepackage(?:\\[[^\\]]*\\])?\\{[^}]*\\b(?:fontspec|unicode-math|polyglossia)\\b"));
    return unicodePackage.match(withoutComments(mainText)).hasMatch() ? QStringLiteral("xelatex")
                                                                      : QStringLiteral("pdflatex");
}

QStringList LatexBuild::arguments(const QString &engine, const QString &mainFileName) {
    const QString mode = engine == QLatin1String("xelatex")  ? QStringLiteral("-pdfxe")
                       : engine == QLatin1String("lualatex") ? QStringLiteral("-pdflua")
                                                             : QStringLiteral("-pdf");
    return {mode, QStringLiteral("-interaction=nonstopmode"), QStringLiteral("-file-line-error"),
            QStringLiteral("-synctex=1"), QStringLiteral("-auxdir=.omatex"), QStringLiteral("-outdir=."),
            mainFileName};
}

QVariantList LatexBuild::parseErrors(const QString &log, const QString &directory) {
    // TeX wraps its log at 79 columns, which can split a long path, but the
    // file:line: start of an error line is short enough to stay whole.
    static const QRegularExpression error(
        QStringLiteral("^(.+?\\.(?:tex|sty|cls|bib|ltx|dtx)):(\\d+): (.*)$"),
        QRegularExpression::MultilineOption);
    QVariantList errors;
    QSet<QString> seen;
    const QDir dir(directory);
    for (auto it = error.globalMatch(log); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        const QString file = QDir::cleanPath(dir.absoluteFilePath(match.captured(1)));
        const int line = match.captured(2).toInt();
        const QString message = match.captured(3).trimmed();
        const QString key = file + QLatin1Char(':') + QString::number(line) + message;
        if (seen.contains(key))
            continue;
        seen.insert(key);
        errors.append(QVariantMap{{QStringLiteral("file"), file},
                                  {QStringLiteral("line"), line},
                                  {QStringLiteral("message"), message}});
    }
    return errors;
}

QVariantList LatexBuild::parseLog(const QString &log, const QString &directory,
                                  const QString &mainFile) {
    static const QRegularExpression fileLineError(
        QStringLiteral("^(.+?\\.(?:tex|sty|cls|bib|ltx|dtx|bbl|aux)):(\\d+): (.*)$"));
    static const QRegularExpression warning(
        QStringLiteral("^(?:LaTeX|Package [\\w-]+|Class [\\w-]+|LaTeX Font|pdfTeX) [Ww]arning: (.*)$"));
    static const QRegularExpression inputLine(QStringLiteral("on input line (\\d+)"));
    static const QRegularExpression badBox(
        QStringLiteral("^((?:Over|Under)full \\\\[hv]box .*?) (?:in paragraph |in alignment |detected )?at lines? (\\d+)"));
    static const QRegularExpression fileName(QStringLiteral("^[^\\s()\\[\\]{}\"]+"));

    const QDir dir(directory);
    QVariantList errors;
    QVariantList warnings;
    QSet<QString> seen;
    // What TeX has open, innermost last; an empty entry is a parenthesis
    // that opened no file.
    QStringList stack;
    const auto currentFile = [&stack, &mainFile]() {
        for (auto it = stack.crbegin(); it != stack.crend(); ++it) {
            if (it->endsWith(QLatin1String(".tex")) || it->endsWith(QLatin1String(".ltx")))
                return *it;
        }
        return mainFile;
    };
    const auto add = [&](QVariantList &list, const QString &file, int line, const QString &message,
                         const QString &severity) {
        const QString key = severity + file + QLatin1Char(':') + QString::number(line) + message;
        if (seen.contains(key))
            return;
        seen.insert(key);
        list.append(QVariantMap{{QStringLiteral("file"), file},
                                {QStringLiteral("line"), line},
                                {QStringLiteral("message"), message},
                                {QStringLiteral("severity"), severity}});
    };

    const QStringList lines = log.split(QLatin1Char('\n'));
    // Lines that quote the document, where its own parentheses would throw
    // the count off: an error's context, and the text of a bad box.
    int quoting = 0;
    bool inBox = false;
    for (qsizetype n = 0; n < lines.size(); ++n) {
        const QString line = lines.at(n);
        if (inBox) {
            if (line.trimmed().isEmpty())
                inBox = false;
            continue;
        }
        if (quoting > 0) {
            --quoting;
            continue;
        }

        const QRegularExpressionMatch error = fileLineError.match(line);
        if (error.hasMatch()) {
            add(errors, QDir::cleanPath(dir.absoluteFilePath(error.captured(1))),
                error.captured(2).toInt(), error.captured(3).trimmed(), QStringLiteral("error"));
            // "l.12 the line" and the rest of it below.
            for (qsizetype k = n + 1; k < lines.size() && k < n + 12; ++k) {
                if (lines.at(k).startsWith(QLatin1String("l."))) {
                    quoting = int(k - n) + 1;
                    break;
                }
            }
            continue;
        }
        if (line.startsWith(QLatin1String("! "))) {
            // A fatal error without a file:line form, such as a missing \end.
            add(errors, currentFile(), 0, line.mid(2).trimmed(), QStringLiteral("error"));
            continue;
        }
        const QRegularExpressionMatch warned = warning.match(line);
        if (warned.hasMatch()) {
            QString message = warned.captured(1).trimmed();
            // A package continues its warning on lines starting "(name)".
            for (qsizetype k = n + 1; k < lines.size() && lines.at(k).startsWith(QLatin1Char('('))
                     && !lines.at(k).startsWith(QLatin1String("(./")) && !lines.at(k).startsWith(QLatin1String("(/")); ++k) {
                message += QLatin1Char(' ') + lines.at(k).section(QLatin1Char(')'), 1).trimmed();
                n = k;
            }
            const QRegularExpressionMatch at = inputLine.match(message);
            message.remove(QRegularExpression(QStringLiteral("\\s*on input line \\d+\\.?$")));
            add(warnings, currentFile(), at.hasMatch() ? at.captured(1).toInt() : 0, message,
                QStringLiteral("warning"));
            continue;
        }
        const QRegularExpressionMatch box = badBox.match(line);
        if (box.hasMatch()) {
            add(warnings, currentFile(), box.captured(2).toInt(), box.captured(1),
                QStringLiteral("badbox"));
            inBox = true;
            continue;
        }

        // Follow the files TeX opens and closes on this line.
        for (qsizetype i = 0; i < line.size(); ++i) {
            const QChar c = line.at(i);
            if (c == QLatin1Char('(')) {
                const QString name = fileName.match(line.mid(i + 1)).captured(0);
                const bool looksLikeFile = !name.isEmpty() && name.contains(QLatin1Char('.'))
                    && (name.startsWith(QLatin1String("./")) || name.startsWith(QLatin1Char('/'))
                        || QFileInfo::exists(dir.absoluteFilePath(name)));
                stack.append(looksLikeFile ? QDir::cleanPath(dir.absoluteFilePath(name)) : QString());
                if (looksLikeFile)
                    i += name.size();
            } else if (c == QLatin1Char(')') && !stack.isEmpty()) {
                stack.removeLast();
            }
        }
    }
    return errors + warnings;
}

QVariantMap LatexBuild::parseSynctexView(const QString &output) {
    QVariantMap values;
    // Only the first box: a line that makes several gives them in order.
    for (const QString &line : output.split(QLatin1Char('\n'))) {
        const int colon = int(line.indexOf(QLatin1Char(':')));
        if (colon <= 0)
            continue;
        const QString key = line.left(colon);
        if (values.contains(key))
            break;
        values.insert(key, line.mid(colon + 1).trimmed());
    }
    if (!values.contains(QStringLiteral("Page")) || !values.contains(QStringLiteral("h")))
        return {};
    // A box can be flat (a rule, or a line SyncTeX only knows the baseline
    // of); give it a line's height so there is something to mark.
    const qreal height = qMax(values.value(QStringLiteral("H")).toDouble(), 10.0);
    return {{QStringLiteral("page"), values.value(QStringLiteral("Page")).toInt() - 1},
            {QStringLiteral("x"), values.value(QStringLiteral("h")).toDouble()},
            {QStringLiteral("y"), values.value(QStringLiteral("v")).toDouble() - height},
            {QStringLiteral("width"), values.value(QStringLiteral("W")).toDouble()},
            {QStringLiteral("height"), height}};
}

QVariantMap LatexBuild::parseSynctexEdit(const QString &output, const QString &directory) {
    QString file;
    int line = 0;
    for (const QString &row : output.split(QLatin1Char('\n'))) {
        if (row.startsWith(QLatin1String("Input:")) && file.isEmpty())
            file = QDir::cleanPath(QDir(directory).absoluteFilePath(row.mid(6).trimmed()));
        else if (row.startsWith(QLatin1String("Line:")) && line == 0)
            line = row.mid(5).trimmed().toInt();
    }
    if (file.isEmpty() || line <= 0)
        return {};
    return {{QStringLiteral("file"), file}, {QStringLiteral("line"), line}};
}

namespace {

QString runSynctex(const QStringList &arguments, const QString &directory) {
    QProcess synctex;
    synctex.setWorkingDirectory(directory);
    synctex.start(QStringLiteral("synctex"), arguments);
    if (!synctex.waitForFinished(3000) || synctex.exitStatus() != QProcess::NormalExit)
        return {};
    return QString::fromUtf8(synctex.readAllStandardOutput());
}

} // namespace

QVariantMap LatexBuild::forwardSearch(const QString &file, int line, int column) const {
    const QUrl pdf = pdfUrl();
    if (!pdf.isValid() || file.isEmpty() || line <= 0)
        return {};
    const QString directory = QFileInfo(m_mainFile).absolutePath();
    return parseSynctexView(runSynctex(
        {QStringLiteral("view"), QStringLiteral("-i"),
         QStringLiteral("%1:%2:%3").arg(line).arg(qMax(0, column)).arg(file),
         QStringLiteral("-o"), pdf.toLocalFile()},
        directory));
}

QVariantMap LatexBuild::inverseSearch(int page, qreal x, qreal y) const {
    const QUrl pdf = pdfUrl();
    if (!pdf.isValid())
        return {};
    const QString directory = QFileInfo(m_mainFile).absolutePath();
    return parseSynctexEdit(runSynctex(
        {QStringLiteral("edit"), QStringLiteral("-o"),
         QStringLiteral("%1:%2:%3:%4").arg(page + 1).arg(x).arg(y).arg(pdf.toLocalFile())},
        directory), directory);
}

int LatexBuild::warningCount() const {
    int count = 0;
    for (const QVariant &issue : m_issues) {
        const QString severity = issue.toMap().value(QStringLiteral("severity")).toString();
        if (severity == QLatin1String("warning") || severity == QLatin1String("badbox"))
            ++count;
    }
    return count;
}

int LatexBuild::checkCount() const {
    return int(m_issues.size() - m_errors.size()) - warningCount();
}

QStringList LatexBuild::chktexArguments(const QString &mainFileName) {
    // Tabs part the fields, as messages hold colons. 12 and 13 ask for
    // more space after a full stop, which \frenchspacing (babel's Italian,
    // French…) leaves out on purpose.
    return {QStringLiteral("-q"), QStringLiteral("-v0"), QStringLiteral("-n12"), QStringLiteral("-n13"),
            QStringLiteral("-f"), QStringLiteral("%f\t%l\t%c\t%n\t%m\n"), mainFileName};
}

QVariantList LatexBuild::parseChktex(const QString &output, const QString &directory) {
    QVariantList checks;
    const QDir dir(directory);
    for (const QString &line : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList fields = line.split(QLatin1Char('\t'));
        if (fields.size() < 5)
            continue;
        bool ok = false;
        const int number = fields.at(1).toInt(&ok);
        if (!ok)
            continue;
        checks.append(QVariantMap{
            {QStringLiteral("file"), QDir::cleanPath(dir.absoluteFilePath(fields.at(0)))},
            {QStringLiteral("line"), number},
            {QStringLiteral("column"), fields.at(2).toInt()},
            {QStringLiteral("message"), fields.mid(4).join(QLatin1Char('\t')).trimmed()},
            {QStringLiteral("severity"), QStringLiteral("check")}});
    }
    return checks;
}

void LatexBuild::startCheck() {
    if (m_mainFile.isEmpty() || QStandardPaths::findExecutable(QStringLiteral("chktex")).isEmpty())
        return;
    const QFileInfo main(m_mainFile);
    auto *check = new QProcess(this);
    m_check = check;
    check->setWorkingDirectory(main.absolutePath());
    connect(check, &QProcess::finished, this, [this, check, directory = main.absolutePath()]() {
        const QVariantList checks = parseChktex(QString::fromUtf8(check->readAllStandardOutput()), directory);
        check->deleteLater();
        m_check = nullptr;
        if (checks.isEmpty())
            return;
        m_issues += checks;
        emit stateChanged();
    });
    connect(check, &QProcess::errorOccurred, this, [this, check](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            check->deleteLater();
            m_check = nullptr;
        }
    });
    check->start(QStringLiteral("chktex"), chktexArguments(main.fileName()));
}
