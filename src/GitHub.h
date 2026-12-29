#pragma once

#include <QByteArray>
#include <QStringList>
#include <QUrl>
#include <QVector>

namespace downloads {

inline constexpr int maxGitHubFiles = 1000;

struct GitHubFolder {
    QString owner;
    QString repo;
    QString ref;   // commit sha, branch or tag
    QString path;  // folder path inside the repository, without leading/trailing slash
    bool blob = false; // /blob/ single-file URL rather than /tree/ folder
};

struct GitHubFile {
    QString repoPath; // path relative to the repository root
    QString relPath;  // path relative to the requested folder (keeps subdirectories)
    QUrl raw;         // raw.githubusercontent.com download URL
    qint64 size = -1;
};

enum class GitHubError { Ok, BadJson, Truncated, Empty, TooMany };

// Parses https://github.com/<owner>/<repo>/tree/<ref>/<path> and the
// single-file form /blob/<ref>/<path>. Only GitHub web URLs are accepted.
bool parseGitHubFolder(const QUrl& url, GitHubFolder& out);

// One recursive tree request gets every file under the folder without
// hitting GitHub's API rate limit with one request per directory.
QUrl gitHubApiUrl(const GitHubFolder& folder);
QUrl gitHubRawUrl(const GitHubFolder& folder, const QString& repoPath);
GitHubError parseGitHubTree(const QByteArray& json, const GitHubFolder& folder, QVector<GitHubFile>& files);

// Walk a public GitHub directory one page at a time. Only enqueue files
// after the last page succeeds. All downloads use the same commit.
class GitHubDirectoryListing {
public:
    explicit GitHubDirectoryListing(const GitHubFolder& folder);
    QUrl nextUrl() const;
    GitHubError appendPage(const QByteArray& json);
    const QVector<GitHubFile>& files() const { return m_files; }
    const GitHubFolder& folder() const { return m_folder; }

private:
    GitHubFolder m_folder;
    QString m_commit;
    QStringList m_directories;
    qsizetype m_next = 0;
    QVector<GitHubFile> m_files;
};

} // namespace downloads
