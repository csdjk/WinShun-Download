#include "GitHub.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace downloads;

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
    }
};

QTEST_GUILESS_MAIN(GitHubTest)
#include "tst_github.moc"
