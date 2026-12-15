#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>

// What `git status --porcelain=v2 --branch -z` says about a repository, read
// into what the file tree marks and the git panel suggests from.
namespace GitStatus {

struct State {
    bool isRepo = false;
    // Empty on a detached HEAD.
    QString branch;
    QString upstream;
    int ahead = 0;
    int behind = 0;
    int staged = 0;
    int unstaged = 0;
    int untracked = 0;
    int conflicts = 0;
    // Repository-relative path to one letter: M modified, A added, D deleted,
    // R renamed, U untracked, ! conflicted.
    QHash<QString, QString> files;

    bool operator==(const State &other) const {
        return isRepo == other.isRepo && branch == other.branch && upstream == other.upstream
            && ahead == other.ahead && behind == other.behind && staged == other.staged
            && unstaged == other.unstaged && untracked == other.untracked
            && conflicts == other.conflicts && files == other.files;
    }
};

State parse(const QByteArray &porcelain);

// The files' codes, plus each folder that holds a change, marked with the
// most pressing code beneath it, so a collapsed folder still shows it.
QHash<QString, QString> withFolders(const QHash<QString, QString> &files);

// How pressing a code is: a conflict before a deletion before an edit.
int urgency(const QString &code);

// A word for the shell: left bare when it is plain, quoted otherwise.
QString shellQuote(const QString &word);

} // namespace GitStatus
