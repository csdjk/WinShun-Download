#include "GitHub.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace downloads;

namespace {
const QString oid = u"dc6c777d94070023edce9ede0d5ef3a86b009f4a"_s;

QJsonObject entry(const QString& path, const QString& type = u"file"_s)
{
    return {{u"name"_s, path.section(u'/', -1)}, {u"path"_s, path}, {u"contentType"_s, type}};
}

QByteArray page(const QString& path, const QJsonArray& entries, const QString& ref = oid,
    const QString& commit = oid, int count = -1)
{
    const QJsonObject info {{u"name"_s, ref}, {u"currentOid"_s, commit}};
    const QJsonObject tree {{u"items"_s, entries}, {u"totalCount"_s, count < 0 ? entries.size() : count}};
    const QJsonObject route {{u"path"_s, path}, {u"refInfo"_s, info}, {u"tree"_s, tree}};
    const QJsonObject payload {{u"codeViewTreeRoute"_s, route}};
    return QJsonDocument(QJsonObject {{u"payload"_s, payload}}).toJson(QJsonDocument::Compact);
}
} // namespace

class GitHubTest : public QObject {
    Q_OBJECT
private slots:
    void parseFolderUrl()
    {
        GitHubFolder gh;
        QVERIFY(parseGitHubFolder(QUrl(u"https://github.com/ZaneAtega/Three-js-Anime-Shader/tree/9fbe00ebf16449e38cf55a1db37dca3fb1b2c879/assets/models/anims/Shorekeeper"_s), gh));
        QCOMPARE(gh.owner, u"ZaneAtega"_s);
        QCOMPARE(gh.repo, u"Three-js-Anime-Shader"_s);
        QCOMPARE(gh.ref, u"9fbe00ebf16449e38cf55a1db37dca3fb1b2c879"_s);
        QCOMPARE(gh.path, u"assets/models/anims/Shorekeeper"_s);
        QVERIFY(!gh.blob);

        QVERIFY(parseGitHubFolder(QUrl(u"https://github.com/a/b/tree/main"_s), gh));
        QVERIFY(gh.path.isEmpty());
        QCOMPARE(gh.ref, u"main"_s);

        QVERIFY(parseGitHubFolder(QUrl(u"https://github.com/a/b/blob/v1.0/README.md"_s), gh));
        QVERIFY(gh.blob);
        QCOMPARE(gh.path, u"README.md"_s);
    }

    void rejectBadUrl()
    {
        GitHubFolder gh;
        QVERIFY(!parseGitHubFolder(QUrl(u"https://example.com/a/b/tree/main/x"_s), gh));
        QVERIFY(!parseGitHubFolder(QUrl(u"https://github.com/a/b/tree/main/%2e%2e/secret"_s), gh));
        QVERIFY(!parseGitHubFolder(QUrl(u"https://github.com/a/b/blob/main"_s), gh));
        QVERIFY(!parseGitHubFolder(QUrl(u"https://user:pass@github.com/a/b/tree/main"_s), gh));
    }

    void urls()
    {
        GitHubFolder gh {u"ZaneAtega"_s, u"Three-js-Anime-Shader"_s, u"9fbe00eb"_s, u"assets/models/anims/Shorekeeper"_s};
        QCOMPARE(gitHubApiUrl(gh).toString(), u"https://api.github.com/repos/ZaneAtega/Three-js-Anime-Shader/git/trees/9fbe00eb?recursive=1"_s);
        QCOMPARE(gitHubRawUrl(gh, u"assets/models/anims/Shorekeeper/Nature.glb"_s).toString(),
            u"https://raw.githubusercontent.com/ZaneAtega/Three-js-Anime-Shader/9fbe00eb/assets/models/anims/Shorekeeper/Nature.glb"_s);
        GitHubFolder spaced {u"a"_s, u"b"_s, u"main"_s, u"dir"_s};
        QCOMPARE(gitHubRawUrl(spaced, u"dir/a b.png"_s).toEncoded(),
            QByteArray("https://raw.githubusercontent.com/a/b/main/dir/a%20b.png"));
    }

    void parseTree()
    {
        const QByteArray json = R"({
          "truncated": false,
          "tree": [
            {"path": "assets/models/anims/Shorekeeper", "mode": "040000", "type": "tree"},
            {"path": "assets/models/anims/Shorekeeper/Nature.glb", "mode": "100644", "type": "blob", "size": 795828},
            {"path": "assets/models/anims/Shorekeeper/Shy.glb", "mode": "100644", "type": "blob", "size": 548604},
            {"path": "assets/other/x.glb", "mode": "100644", "type": "blob", "size": 10},
            {"path": "assets/models/anims/Shorekeeper/sub", "mode": "160000", "type": "commit"}
          ]
        })";
        GitHubFolder gh {u"ZaneAtega"_s, u"Three-js-Anime-Shader"_s, u"9fbe00eb"_s, u"assets/models/anims/Shorekeeper"_s};
        QVector<GitHubFile> files;
        QCOMPARE(parseGitHubTree(json, gh, files), GitHubError::Ok);
        QCOMPARE(files.size(), 2);
        QCOMPARE(files[0].relPath, u"Nature.glb"_s);
        QCOMPARE(files[0].size, qint64(795828));
        QCOMPARE(files[1].relPath, u"Shy.glb"_s);
        QVERIFY(files[0].raw.toString().endsWith(u"/Nature.glb"_s));

        QCOMPARE(parseGitHubTree(R"({"truncated":true,"tree":[]})", gh, files), GitHubError::Truncated);
        QCOMPARE(parseGitHubTree("not json", gh, files), GitHubError::BadJson);
        QCOMPARE(parseGitHubTree(R"({"tree":[]})", gh, files), GitHubError::Empty);
        gh.path = u"dir"_s;
        QCOMPARE(parseGitHubTree(R"({"tree":[{"path":"dir/a","type":"blob"},{"path":"dir/../b","type":"blob"}]})",
            gh, files), GitHubError::BadJson);
        QVERIFY(files.isEmpty());
    }

    void ganyuSubfolders()
    {
        const auto url = QUrl(u"https://github.com/zeroruka/GI-Assets/tree/main/Models/Characters/Ganyu"_s);
        GitHubFolder gh;
        QVERIFY(parseGitHubFolder(url, gh));
        GitHubDirectoryListing listing(gh);
        QCOMPARE(listing.nextUrl(), url);
        const auto a = gh.path + u"/Default"_s;
        const auto b = gh.path + u"/Yu"_s;
        const auto texture = u"/Avatar_Girl_Tex_FaceLightmap.png"_s;
        QCOMPARE(listing.appendPage(page(gh.path, {entry(a, u"directory"_s), entry(b, u"directory"_s)}, gh.ref)), GitHubError::Ok);
        const auto tree = u"https://github.com/zeroruka/GI-Assets/tree/"_s + oid + u'/';
        QCOMPARE(listing.nextUrl().toString(), tree + a);
        QCOMPARE(listing.appendPage(page(a, {entry(a + texture), entry(a + u"/Materials"_s, u"directory"_s)})), GitHubError::Ok);
        QCOMPARE(listing.nextUrl().toString(), tree + b);
        QCOMPARE(listing.appendPage(page(b, {entry(b + texture)})), GitHubError::Ok);
        QCOMPARE(listing.nextUrl().toString(), tree + a + u"/Materials"_s);
        QCOMPARE(listing.appendPage(page(a + u"/Materials"_s, {entry(a + u"/Materials/材质 #1.json"_s)})), GitHubError::Ok);
        QVERIFY(listing.nextUrl().isEmpty());
        const auto& files = listing.files();
        QCOMPARE(files.size(), 3);
        QCOMPARE(files[0].relPath, u"Default"_s + texture);
        QCOMPARE(files[1].relPath, u"Yu"_s + texture);
        QCOMPARE(files[2].relPath, u"Default/Materials/材质 #1.json"_s);
        QCOMPARE(files[2].raw.toEncoded(), "https://raw.githubusercontent.com/zeroruka/GI-Assets/" + oid.toLatin1()
            + "/Models/Characters/Ganyu/Default/Materials/%E6%9D%90%E8%B4%A8%20%231.json");
    }

    void branchRootAndCollapsedDirectories()
    {
        GitHubDirectoryListing listing({u"a"_s, u"b"_s, u"feature"_s, u"v2"_s});
        const auto directory = u"assets/sub #1"_s;
        auto item = entry(directory, u"directory"_s);
        item.insert(u"name"_s, directory);
        item.insert(u"hasSimplifiedPath"_s, true);
        QCOMPARE(listing.appendPage(page(u"/"_s, {item, entry(u"link"_s, u"symlink_file"_s),
            entry(u"other"_s, u"submodule"_s)}, u"feature/v2"_s)), GitHubError::Ok);
        QCOMPARE(listing.folder().ref, u"feature/v2"_s);
        QVERIFY(listing.folder().path.isEmpty());
        QVERIFY(listing.nextUrl().toEncoded().endsWith("/assets/sub%20%231"));
        QCOMPARE(listing.appendPage(page(directory, {entry(directory + u"/x.png"_s)})), GitHubError::Ok);
        QCOMPARE(listing.files().size(), 1);
        QCOMPARE(listing.files().first().relPath, u"assets/sub #1/x.png"_s);

        GitHubDirectoryListing abbreviated({u"a"_s, u"b"_s, oid.left(8), u"dir"_s});
        QCOMPARE(abbreviated.appendPage(page(u"dir"_s, {entry(u"dir/link"_s, u"symlink_directory"_s)})), GitHubError::Empty);
        QVERIFY(abbreviated.nextUrl().isEmpty());
    }

    void rejectInvalidPages_data()
    {
        QTest::addColumn<QByteArray>("json");
        const auto dir = u"dir"_s;
        const auto main = u"main"_s;
        const auto file = entry(u"dir/item.txt"_s);
        QTest::newRow("html") << QByteArray("<html>");
        QTest::newRow("missing route") << QByteArray("{}");
        QTest::newRow("bad commit") << page(dir, {file}, main, u"oops"_s);
        QTest::newRow("wrong ref") << page(dir, {file}, u"dev"_s);
        QTest::newRow("wrong scope") << page(u"/"_s, {entry(u"outside"_s)}, main);
        QTest::newRow("outside") << page(dir, {file, entry(u"dir2/image"_s)}, main);
        QTest::newRow("dot segment") << page(dir, {file, entry(u"dir/.."_s, u"directory"_s)}, main);
        QTest::newRow("backslash") << page(dir, {file, entry(u"dir/..\\hidden"_s)}, main);
        QTest::newRow("duplicate") << page(dir, {file, file}, main);
        QTest::newRow("unrecognized") << page(dir, {file, entry(u"dir/unknown"_s, u"other"_s)}, main);
    }

    void rejectInvalidPages()
    {
        QFETCH(QByteArray, json);
        GitHubDirectoryListing listing({u"a"_s, u"b"_s, u"main"_s, u"dir"_s});
        QCOMPARE(listing.appendPage(json), GitHubError::BadJson);
        QVERIFY(listing.files().isEmpty());
        QVERIFY(listing.nextUrl().isEmpty());
    }

    void discardPartialResults()
    {
        GitHubDirectoryListing listing({u"a"_s, u"b"_s, u"main"_s, u"dir"_s});
        const auto child = u"dir/sub"_s;
        QCOMPARE(listing.appendPage(page(u"dir"_s, {entry(u"dir/file"_s), entry(child, u"directory"_s)}, u"main"_s)), GitHubError::Ok);
        auto moved = listing;
        QCOMPARE(moved.appendPage(page(child, {}, oid, QString(40, u'a'))), GitHubError::BadJson);
        QVERIFY(moved.files().isEmpty());
        QCOMPARE(listing.appendPage(page(child, {}, oid, oid, 1)), GitHubError::Truncated);
        QVERIFY(listing.files().isEmpty());
        QVERIFY(listing.nextUrl().isEmpty());
    }

    void limitFilesAndDirectories()
    {
        for (const auto& type : {u"file"_s, u"directory"_s}) {
            GitHubDirectoryListing listing({u"a"_s, u"b"_s, u"main"_s, {}});
            QJsonArray entries;
            for (int i = 0; i <= maxGitHubFiles; ++i)
                entries.append(entry(QString::number(i), type));
            QCOMPARE(listing.appendPage(page(u"/"_s, entries, u"main"_s)), GitHubError::TooMany);
            QVERIFY(listing.files().isEmpty());
            QVERIFY(listing.nextUrl().isEmpty());
        }
    }
};

QTEST_GUILESS_MAIN(GitHubTest)
#include "tst_github.moc"
