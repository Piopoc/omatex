#include "latexbuild.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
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

void LatexBuild::setSourceFile(const QString &path) {
    m_sourceFile = path;
    const QString main = path.isEmpty() ? QString() : findMainFile(path);
    if (main == m_mainFile)
        return;
    m_mainFile = main;
    m_errors.clear();
    emit mainFileChanged();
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
    const QString main = findMainFile(m_sourceFile);
    if (main != m_mainFile) {
        m_mainFile = main;
        emit mainFileChanged();
    }
    const QFileInfo info(m_mainFile);
    m_engine = engineFor(readText(m_mainFile));

    auto *process = new QProcess(this);
    m_process = process;
    process->setWorkingDirectory(info.absolutePath());
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        finish(exitCode, status != QProcess::NormalExit);
    });
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish(-1, true);
    });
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
    m_errors = parseErrors(log, directory);
    if (m_errors.isEmpty() && (crashed || exitCode != 0)) {
        // latexmk itself failed: missing, or stopped before TeX could say why.
        const QString reason = exitCode == -1
            ? tr("latexmk could not be started; is TeX Live installed?")
            : output.trimmed().section(QLatin1Char('\n'), -1);
        m_errors.append(QVariantMap{{QStringLiteral("file"), m_mainFile},
                                    {QStringLiteral("line"), 0},
                                    {QStringLiteral("message"), reason}});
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
