#include "GitHub.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace downloads {
namespace {

constexpr int maxFiles = 1000;

bool safeSegment(const QString& segment)
{
    if (segment.isEmpty() || segment == u"."_s || segment == u".."_s || segment.size() > 256)
        return false;
    for (QChar c : segment)
        if (c == u'\\' || c == u'/' || c == u':' || c.category() == QChar::Other_Control || c == QChar::Null)
            return false;
    return true;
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
    const auto tree = root.value(u"tree"_s).toArray();
    if (tree.isEmpty())
        return GitHubError::Empty;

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
        if (rel.isEmpty())
            continue;
        bool valid = true;
        for (const auto& segment : rel.split(u"/"_s, Qt::SkipEmptyParts))
            if (!safeSegment(segment)) {
                valid = false;
                break;
            }
        if (!valid)
            continue;
        files.append(GitHubFile {path, rel, gitHubRawUrl(folder, path), item.value(u"size"_s).toInteger(-1)});
        if (files.size() > maxFiles)
            return GitHubError::TooMany;
    }
    return files.isEmpty() ? GitHubError::Empty : GitHubError::Ok;
}

} // namespace downloads
