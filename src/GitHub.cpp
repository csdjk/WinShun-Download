#include "GitHub.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace downloads {
namespace {

constexpr int maxDirectories = 1000;

bool safeSegment(const QString& segment)
{
    if (segment.isEmpty() || segment == u"."_s || segment == u".."_s || segment.size() > 256)
        return false;
    for (QChar c : segment)
        if (c == u'\\' || c == u'/' || c == u':' || c.category() == QChar::Other_Control || c == QChar::Null)
            return false;
    return true;
}

bool safePath(const QString& path)
{
    if (path.isEmpty() || path.size() > 8192)
        return false;
    const auto parts = path.split(u'/');
    return std::all_of(parts.cbegin(), parts.cend(), safeSegment);
}

QString joinedPath(const QString& parent, const QString& child)
{
    if (parent.isEmpty())
        return child;
    return child.isEmpty() ? parent : parent + u'/' + child;
}

QString encodePath(const QString& path)
{
    QStringList out;
    for (const auto& segment : path.split(u'/', Qt::SkipEmptyParts))
        out.append(QString::fromLatin1(QUrl::toPercentEncoding(segment, "-._~")));
    return out.join(u"/"_s);
}

} // namespace

bool parseGitHubFolder(const QUrl& url, GitHubFolder& out)
{
    if (!url.isValid() || (url.scheme() != u"https"_s && url.scheme() != u"http"_s))
        return false;
    if (url.host().compare(u"github.com"_s, Qt::CaseInsensitive) != 0)
        return false;
    if (url.authority().contains(u'@'))
        return false;
    const int port = url.port(-1);
    if (port != -1 && port != 80 && port != 443)
        return false;

    const auto parts = url.path(QUrl::FullyDecoded).split(u'/', Qt::SkipEmptyParts);
    if (parts.size() < 4)
        return false;
    static const QRegularExpression name(uR"(^[A-Za-z0-9_.-]+$)"_s);
    const QString owner = parts.at(0);
    const QString repo = parts.at(1);
    const QString kind = parts.at(2);
    if (!name.match(owner).hasMatch() || !name.match(repo).hasMatch()
        || owner == u"."_s || owner == u".."_s || repo == u"."_s || repo == u".."_s)
        return false;
    if (kind != u"tree"_s && kind != u"blob"_s)
        return false;

    const QString ref = parts.at(3);
    if (!safeSegment(ref))
        return false;
    QStringList path;
    for (int i = 4; i < parts.size(); ++i) {
        if (!safeSegment(parts.at(i)))
            return false;
        path.append(parts.at(i));
    }
    const QString folder = path.join(u"/"_s);
    if (kind == u"blob"_s && folder.isEmpty())
        return false;

    out = GitHubFolder {owner, repo, ref, folder, kind == u"blob"_s};
    return true;
}

QUrl gitHubApiUrl(const GitHubFolder& folder)
{
    const QString owner = QString::fromLatin1(QUrl::toPercentEncoding(folder.owner, "-._~"));
    const QString repo = QString::fromLatin1(QUrl::toPercentEncoding(folder.repo, "-._~"));
    const QString ref = QString::fromLatin1(QUrl::toPercentEncoding(folder.ref, "-._~"));
    return QUrl(u"https://api.github.com/repos/%1/%2/git/trees/%3?recursive=1"_s.arg(owner, repo, ref));
}

QUrl gitHubRawUrl(const GitHubFolder& folder, const QString& repoPath)
{
    const QString owner = QString::fromLatin1(QUrl::toPercentEncoding(folder.owner, "-._~"));
    const QString repo = QString::fromLatin1(QUrl::toPercentEncoding(folder.repo, "-._~"));
    const QString ref = QString::fromLatin1(QUrl::toPercentEncoding(folder.ref, "-._~"));
    return QUrl(u"https://raw.githubusercontent.com/%1/%2/%3/%4"_s.arg(owner, repo, ref, encodePath(repoPath)));
}

GitHubError parseGitHubTree(const QByteArray& json, const GitHubFolder& folder, QVector<GitHubFile>& files)
{
    files.clear();
    QJsonParseError error {};
    const auto doc = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
        return GitHubError::BadJson;
    const auto root = doc.object();
    if (root.value(u"truncated"_s).toBool())
        return GitHubError::Truncated;
    if (!root.value(u"tree"_s).isArray())
        return GitHubError::BadJson;
    const auto tree = root.value(u"tree"_s).toArray();

    QVector<GitHubFile> parsed;
    QSet<QString> seen;
    const QString prefix = folder.path.isEmpty() ? QString() : folder.path + u"/"_s;
    for (const auto& value : tree) {
        const auto item = value.toObject();
        if (item.value(u"type"_s).toString() != u"blob"_s)
            continue;
        const QString mode = item.value(u"mode"_s).toString();
        if (mode == u"160000"_s || mode == u"120000"_s) // submodule or symlink
            continue;
        const QString path = item.value(u"path"_s).toString();
        if (!prefix.isEmpty() && !path.startsWith(prefix))
            continue;
        const QString rel = prefix.isEmpty() ? path : path.mid(prefix.size());
        if (!safePath(rel) || seen.contains(rel))
            return GitHubError::BadJson;
        seen.insert(rel);
        if (parsed.size() >= maxGitHubFiles)
            return GitHubError::TooMany;
        parsed.append(GitHubFile {path, rel, gitHubRawUrl(folder, path), item.value(u"size"_s).toInteger(-1)});
    }
    files.swap(parsed);
    return files.isEmpty() ? GitHubError::Empty : GitHubError::Ok;
}

GitHubDirectoryListing::GitHubDirectoryListing(const GitHubFolder& folder)
    : m_folder(folder), m_directories {folder.path}
{
}

QUrl GitHubDirectoryListing::nextUrl() const
{
    if (m_next >= m_directories.size())
        return {};
    const auto rest = joinedPath(m_next ? m_commit : m_folder.ref, m_directories.at(m_next));
    QUrl url(u"https://github.com"_s);
    url.setPath(u"/%1/%2/tree/%3"_s.arg(m_folder.owner, m_folder.repo, rest));
    return url;
}

GitHubError GitHubDirectoryListing::appendPage(const QByteArray& json)
{
    const auto fail = [this](GitHubError error = GitHubError::BadJson) {
        m_directories.clear();
        m_files.clear();
        return error;
    };
    if (m_next >= m_directories.size())
        return fail();
    const auto route = QJsonDocument::fromJson(json).object().value(u"payload"_s).toObject()
        .value(u"codeViewTreeRoute"_s).toObject();
    const auto info = route.value(u"refInfo"_s).toObject();
    const auto ref = info.value(u"name"_s).toString();
    const auto oid = info.value(u"currentOid"_s).toString();
    auto path = route.value(u"path"_s).toString();
    static const QRegularExpression commit(uR"(\A[0-9a-fA-F]{40}\z)"_s);
    if (!commit.match(oid).hasMatch() || !safePath(ref) || (path != u"/" && !safePath(path))
        || (commit.match(ref).hasMatch() && ref.compare(oid, Qt::CaseInsensitive) != 0))
        return fail();
    if (path == u"/")
        path.clear();
    if (!m_next) {
        // GitHub resolves the boundary between a branch containing slashes
        // and the requested path. It may also expand an abbreviated SHA.
        const bool expanded = ref == oid && m_folder.ref.size() >= 4
            && oid.startsWith(m_folder.ref, Qt::CaseInsensitive) && path == m_folder.path;
        if (!expanded && joinedPath(ref, path) != joinedPath(m_folder.ref, m_folder.path))
            return fail();
        m_folder.ref = ref;
        m_folder.path = path;
        m_commit = oid;
    } else if (ref != m_commit || oid != m_commit || path != m_directories.at(m_next)) {
        return fail();
    }

    const auto tree = route.value(u"tree"_s).toObject();
    const auto total = tree.value(u"totalCount"_s).toInteger(-1);
    const auto items = tree.value(u"items"_s);
    if (!items.isArray() || total < 0)
        return fail();
    const auto entries = items.toArray();
    if (tree.value(u"truncated"_s).toBool() || total > entries.size())
        return fail(GitHubError::Truncated);
    if (total != entries.size())
        return fail();

    GitHubFolder pinned = m_folder;
    pinned.ref = m_commit;
    const auto offset = m_folder.path.isEmpty() ? 0 : m_folder.path.size() + 1;
    QSet<QString> children;
    for (const auto& value : entries) {
        const auto item = value.toObject();
        const auto type = item.value(u"contentType"_s).toString();
        const auto name = item.value(u"name"_s).toString();
        const auto repoPath = item.value(u"path"_s).toString();
        const bool collapsed = type == u"directory" && item.value(u"hasSimplifiedPath"_s).toBool();
        const auto child = name.section(u'/', 0, 0);
        if (!(collapsed ? safePath(name) : safeSegment(name)) || children.contains(child)
            || repoPath != joinedPath(path, name))
            return fail();
        children.insert(child);
        if (type == u"directory") {
            if (m_directories.size() >= maxDirectories)
                return fail(GitHubError::TooMany);
            m_directories.append(repoPath);
        } else if (type == u"file") {
            if (m_files.size() >= maxGitHubFiles)
                return fail(GitHubError::TooMany);
            m_files.append(GitHubFile {repoPath, repoPath.mid(offset), gitHubRawUrl(pinned, repoPath)});
        } else if (type != u"submodule" && type != u"symlink" && !type.startsWith(u"symlink_")) {
            return fail();
        }
    }
    ++m_next;
    return m_next == m_directories.size() && m_files.isEmpty() ? GitHubError::Empty : GitHubError::Ok;
}

} // namespace downloads
