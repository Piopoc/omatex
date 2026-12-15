#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QVariantList>

class QProcess;

// Compiles the document's project with latexmk whenever it is saved, and
// says where the PDF is and what went wrong. Auxiliary files go to a hidden
// .omatex folder beside the main file; the PDF and its SyncTeX data land
// next to it, as a command-line build would leave them.
class LatexBuild : public QObject {
    Q_OBJECT
    // idle, running, succeeded, or failed (built with errors, or not at all).
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(QUrl pdfUrl READ pdfUrl NOTIFY pdfChanged)
    // Counts up each time the PDF is written again, so a view showing the
    // same file knows to reload it.
    Q_PROPERTY(int pdfRevision READ pdfRevision NOTIFY pdfChanged)
    // {file, line, message, severity} for each error in the last build.
    Q_PROPERTY(QVariantList errors READ errors NOTIFY stateChanged)
    // The errors, then the warnings and bad boxes, of the last build.
    Q_PROPERTY(QVariantList issues READ issues NOTIFY stateChanged)
    Q_PROPERTY(int warningCount READ warningCount NOTIFY stateChanged)
    // chktex's advice on the sources, listed after the warnings with
    // severity "check".
    Q_PROPERTY(int checkCount READ checkCount NOTIFY stateChanged)
    Q_PROPERTY(QString mainFile READ mainFile NOTIFY mainFileChanged)
    // The main files chosen from the file tree, folder to file.
    Q_PROPERTY(QVariantMap chosenMainFiles READ chosenMainFiles NOTIFY mainFileChanged)
    Q_PROPERTY(QString engine READ engine NOTIFY stateChanged)
    // auto, or the engine chosen for this main file: pdflatex, xelatex or
    // lualatex. A choice wins over "% !TEX program" and the packages.
    Q_PROPERTY(QString engineChoice READ engineChoice NOTIFY engineChanged)
    // What auto picks for the main file as it is now.
    Q_PROPERTY(QString detectedEngine READ detectedEngine NOTIFY engineChanged)

public:
    explicit LatexBuild(QObject *parent = nullptr);
    ~LatexBuild() override;

    QString state() const { return m_state; }
    QUrl pdfUrl() const;
    int pdfRevision() const { return m_pdfRevision; }
    QVariantList errors() const { return m_errors; }
    QVariantList issues() const { return m_issues; }
    int warningCount() const;
    int checkCount() const;
    QString mainFile() const { return m_mainFile; }
    QVariantMap chosenMainFiles() const;
    // Makes a file the main one for its folder and those below, for the
    // files there that are no document of their own; choosing it again
    // takes the choice back.
    Q_INVOKABLE void chooseMainFile(const QString &path);
    // The file chosen for the nearest folder holding the path, if any.
    static QString chosenMainFor(const QString &path, const QVariantMap &chosen);
    // What builds for the file being edited: a "% !TEX root" line, a
    // \documentclass of its own, the file chosen in the tree, or the one
    // findMainFile finds, in that order.
    static QString mainFileFor(const QString &path, const QVariantMap &chosen);
    QString engine() const { return m_engine; }
    QString engineChoice() const;
    QString detectedEngine() const;
    Q_INVOKABLE void chooseEngine(const QString &engine);
    // Throws the auxiliary files away and builds again, for when they have
    // got out of step with the sources (a bibliography gone wrong, say).
    Q_INVOKABLE void compileFromScratch();

    // The file being edited; the project's main file is found from it.
    // An empty path leaves nothing to build.
    void setSourceFile(const QString &path);
    // Builds after a short pause, so a burst of saves makes one build.
    Q_INVOKABLE void request();
    // Builds now, or right after the build already running.
    Q_INVOKABLE void compile();

    // The file to build: a "% !TEX root = …" line names it; a file with its
    // own \documentclass is it; otherwise the .tex file in this folder or the
    // one above that has a \documentclass, preferring one that includes this.
    static QString findMainFile(const QString &path);
    // pdflatex, xelatex or lualatex: a "% !TEX program = …" line picks it,
    // and fontspec, unicode-math or polyglossia call for xelatex.
    static QString engineFor(const QString &mainText);
    static QStringList arguments(const QString &engine, const QString &mainFileName);
    // The errors in a log written with -file-line-error, their files made
    // absolute against the main file's folder.
    static QVariantList parseErrors(const QString &log, const QString &directory);
    // Errors first, then warnings and bad boxes, each {file, line, message,
    // severity}. A warning names no file, so the file is the one TeX had open
    // there, followed through the "(./file.tex … )" the log is written with;
    // the log must be unwrapped (max_print_line) for that to hold.
    static QVariantList parseLog(const QString &log, const QString &directory,
                                 const QString &mainFile);

    // SyncTeX, from a place in the source to the box on a page it made,
    // {page, x, y, width, height} in PDF points from the page's top left,
    // or empty when the PDF has nothing for that line.
    Q_INVOKABLE QVariantMap forwardSearch(const QString &file, int line, int column) const;
    // And back: {file, line} for a point on a page (counted from 0).
    Q_INVOKABLE QVariantMap inverseSearch(int page, qreal x, qreal y) const;
    static QVariantMap parseSynctexView(const QString &output);
    // chktex's lines, written with checkFormat(): {file, line, column,
    // message, severity "check"}.
    static QVariantList parseChktex(const QString &output, const QString &directory);
    static QStringList chktexArguments(const QString &mainFileName);
    static QVariantMap parseSynctexEdit(const QString &output, const QString &directory);

signals:
    void stateChanged();
    void pdfChanged();
    void mainFileChanged();
    void engineChanged();

private:
    void setState(const QString &state);
    void finish(int exitCode, bool crashed);
    void startCheck();

    QString m_sourceFile;
    QString m_mainFile;
    QString m_engine = QStringLiteral("pdflatex");
    QString m_state = QStringLiteral("idle");
    QVariantList m_errors;
    QVariantList m_issues;
    int m_pdfRevision = 0;
    qint64 m_startedAt = 0;
    bool m_again = false;
    bool m_clean = false;
    QPointer<QProcess> m_process;
    QPointer<QProcess> m_check;
    QTimer m_delay;
};
