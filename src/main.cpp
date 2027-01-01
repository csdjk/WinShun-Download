#include "BrowserBridge.h"
#include "BrowserSetup.h"
#include "DownloadTray.h"
#include "DownloadTask.h"
#include "ProgressPopup.h"
#include "Transfer.h"
#include "Http.h"
#include "GitHub.h"
#include "Protocol.h"

#include <QByteArrayView>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>
#include <windows.h>
#include <dpapi.h>

#include <algorithm>
#include <cstdio>
#include <optional>
#include <utility>

using namespace Qt::StringLiterals;
using Object = QJsonObject;
using Array = QJsonArray;

namespace downloads {
namespace {

// The host accepts 2000 rows per list. Leave room for existing downloads
// when adding an entire GitHub folder at once.
constexpr int maxJobs = 2000;
constexpr int maxQueueBytes = 8 * 1024 * 1024;

QString bytes(qint64 value)
{
    static const QStringList units {u"B"_s, u"KiB"_s, u"MiB"_s, u"GiB"_s, u"TiB"_s};
    double number = double(value);
    int unit = 0;
    while (number >= 1024 && unit < units.size() - 1) {
        number /= 1024;
        ++unit;
    }
    return QString::number(number, 'f', unit > 0 && number < 100 ? 1 : 0) + u' ' + units[unit];
}

// Direct links can contain temporary credentials. Protect the entire queue
// for this Windows user and omit the link altogether on completion.
QByteArray protect(QByteArray input, bool encrypt)
{
    DATA_BLOB in {DWORD(input.size()), reinterpret_cast<BYTE*>(input.data())}, out {};
    const BOOL ok = encrypt ? CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)
                            : CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
    if (!ok)
        return {};
    const QByteArray result(reinterpret_cast<const char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return result;
}

Object button(const QString& id, const QString& text, const QString& icon, bool primary = false)
{
    return {{u"type"_s, u"button"_s}, {u"id"_s, id}, {u"text"_s, text}, {u"icon"_s, icon},
        {u"variant"_s, primary ? u"primary"_s : u"default"_s}};
}

class Manager : public QObject {
public:
    Manager(Protocol& protocol, const Object& params) : rpc(protocol)
    {
        zh = params.value(u"locale"_s).toString() == u"zh";
        hostUi = params.value(u"capabilities"_s).toObject().value(u"hostUi"_s).toBool();
        look = params.value(u"appearance"_s).toObject().value(u"nativeLook"_s).toObject();
        popup.clicked = [this](ProgressPopup::Action action, const QString& id) {
            // Leave the native button's window procedure before mutating the queue.
            QTimer::singleShot(0, this, [this, action, id] { popupAction(action, id); });
        };
        tray.clicked = [this](DownloadTray::Action action) {
            QTimer::singleShot(0, this, [this, action] {
                switch (action) {
                case DownloadTray::Toggle:
                    if (popupHidden)
                        return restorePopup();
                    return popupAction(ProgressPopup::Hide, {});
                case DownloadTray::Manage: return show();
                case DownloadTray::History: return showHistory();
                case DownloadTray::PauseAll: return popupAction(ProgressPopup::PauseAll, {});
                case DownloadTray::ResumeAll: return popupAction(ProgressPopup::ResumeAll, {});
                }
            });
        };
        clock.start();
        popupTimer.setSingleShot(true);
        connect(&popupTimer, &QTimer::timeout, this, [this] { refreshPopup(downloadTasks(jobs)); });
        settings = params.value(u"settings"_s).toObject();
        const auto dir = params.value(u"dataDir"_s).toString();
        if (QDir::isAbsolutePath(dir) && QDir().mkpath(dir))
            queue = QDir(dir).filePath(u"downloads.dat"_s);
        loadProxy();
        load();
        browserTimeout.setSingleShot(true);
        connect(&browserTimeout, &QTimer::timeout, this, [this] { update(); });
        browser.onPing = [this] {
            const bool first = !browserTimeout.isActive();
            browserTimeout.start(300000);
            if (first) {
                update();
                if (setup.ready())
                    rememberIntro();
                if (setupOpen)
                    rpc.tool(u"ui_close"_s, {{u"id"_s, u"setup"_s}});
            }
        };
        configureBrowser();
        if (setup.ready() && hostUi && !QFileInfo::exists(guideMarker())) {
            QTimer::singleShot(1200, this, [this] {
                if (!setup.ready() || browserTimeout.isActive() || setupOpen || QFileInfo::exists(guideMarker()))
                    return;
                const auto store = setup.defaultStore();
                if (store.isEmpty()) {
                    showSetup();
                    return;
                }
                rpc.tool(u"open_url"_s, {{u"url"_s, store}}, [this](const QJsonValue&, const QString& reason) {
                    if (reason.isEmpty())
                        rememberIntro();
                    else if (setup.ready() && !browserTimeout.isActive())
                        showSetup();
                });
            });
        }
        connect(&rpc, &Protocol::requested, this, &Manager::request);
        connect(&rpc, &Protocol::notified, this, &Manager::event);
        connect(&rpc, &Protocol::closed, this, &Manager::shutdown);
        connect(&tick, &QTimer::timeout, this, [this] {
            for (auto* job : std::as_const(jobs))
                if (job->state == Transfer::Running)
                    job->sample();
            if (++ticks % 5 == 0)
                save();
            update();
        });
    }

    void update()
    {
        const auto tasks = downloadTasks(jobs);
        sampleFolders(tasks);
        int running = 0, waiting = 0, failed = 0, done = 0;
        qint64 speed = 0;
        double fractions = 0;
        bool unknown = false, canResume = false;
        const DownloadTask* opened = nullptr;
        for (const auto& task : tasks) {
            if (task.id() == detailsId)
                opened = &task;
            canResume |= task.paused > 0;
            if (task.running) {
                ++running;
                speed += taskSpeed(task);
                if (task.progress() >= 0)
                    fractions += task.progress();
                else
                    unknown = true;
            }
            waiting += task.state() == Transfer::Queued;
            failed += task.state() == Transfer::Failed;
            done += task.state() == Transfer::Done;
        }
        const int paused = int(tasks.size()) - running - waiting - done - failed;
        const QString summary = running
            ? (zh ? u"%1 个下载中 · %2/s · %3 个等待"_s : u"%1 active · %2/s · %3 queued"_s).arg(running).arg(bytes(speed)).arg(waiting)
            : (zh ? u"%1 个已完成 · %2 个已暂停 · %3 个失败"_s : u"%1 complete · %2 paused · %3 failed"_s).arg(done).arg(paused).arg(failed);
        const double progress = unknown || !running ? -1 : fractions / running;
        const QString status = !storageOk ? (zh ? u"无法读写任务记录"_s : u"Cannot read or save the queue"_s)
                                         : jobs.isEmpty() ? (zh ? u"暂无下载任务"_s : u"No downloads"_s) : summary;
        Object report {{u"text"_s, status}, {u"tone"_s, running ? u"busy"_s : failed || !storageOk ? u"error"_s : u"idle"_s},
            {u"actions"_s, Array {Object {{u"id"_s, u"manage"_s}, {u"title"_s, title()}},
                Object {{u"id"_s, u"setup"_s}, {u"title"_s, zh ? u"连接浏览器"_s : u"Connect browser"_s}}}}};
        if (!browserError.isEmpty()) {
            report.insert(u"text"_s, browserError);
            report.insert(u"tone"_s, u"error"_s);
        } else if (browser.active()) {
            report.insert(u"text"_s, status + u" · "_s + browserStatus());
        }
        if (progress >= 0)
            report.insert(u"progress"_s, progress);
        if (report != lastReport) {
            rpc.notify(u"winshun/status"_s, report);
            lastReport = report;
        }
        if (running && !tick.isActive())
            tick.start(1000);
        if (!running)
            tick.stop();
        refreshPopup(tasks);
        if (!detailsId.isEmpty()) {
            if (opened)
                updateDetails(*opened);
            else
                closeDetails();
        }
        if (historyOpen) {
            const auto completed = rows(tasks, true);
            if (completed != lastHistory) {
                lastHistory = completed;
                rpc.tool(u"ui_update"_s, {{u"id"_s, u"history"_s}, {u"patch"_s, Object {
                    {u"completed"_s, Object {{u"items"_s, completed}}}}}});
            }
        }
        if (!visible)
            return;
        Object patch {
            {u"jobs"_s, Object {{u"items"_s, rows(tasks)}}},
            {u"summary"_s, Object {{u"text"_s, status}}},
            {u"bar"_s, Object {{u"value"_s, progress}, {u"visible"_s, running > 0}}},
            {u"showPopup"_s, Object {{u"disabled"_s, !popupHidden}}},
            {u"pauseAll"_s, Object {{u"disabled"_s, !running && !waiting}}},
            {u"resumeAll"_s, Object {{u"disabled"_s, !canResume}}},
            {u"clear"_s, Object {{u"disabled"_s, !done}}}
        };
        rpc.tool(u"ui_update"_s, {{u"id"_s, u"main"_s}, {u"patch"_s, patch}});
    }

private:
    QString title() const { return zh ? u"下载管理"_s : u"Downloads"_s; }

    QString folder() const
    {
        const auto path = settings.value(u"folder"_s).toString().trimmed();
        return path.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DownloadLocation) : QDir::fromNativeSeparators(path);
    }

    int limit(const QString& key, int fallback, int maximum) const
    {
        const int value = settings.value(key).toVariant().toInt();
        return value > 0 && value <= maximum ? value : fallback;
    }

    void load()
    {
        QFile file(queue);
        if (queue.isEmpty() || !file.exists()) {
            storageOk = !queue.isEmpty();
            return;
        }
        if (!file.open(QIODevice::ReadOnly) || file.size() > maxQueueBytes) {
            readable = storageOk = false;
            return;
        }
        const auto saved = QJsonDocument::fromJson(protect(file.readAll(), false));
        if (!saved.isArray() || saved.array().size() > maxJobs) {
            readable = storageOk = false;
            return;
        }
        QHash<QString, QString> roots;
        QSet<QString> ids;
        for (const auto item : saved.array()) {
            auto* job = Transfer::restore(item.toObject(), this);
            if (!job || ids.contains(job->id) || roots.contains(job->id)
                || (!job->groupId.isEmpty() && (job->groupId == job->id || ids.contains(job->groupId)
                    || roots.value(job->groupId, job->groupRoot) != job->groupRoot))) {
                delete job;
                readable = storageOk = false;
                return;
            }
            ids.insert(job->id);
            if (!job->groupId.isEmpty())
                roots.insert(job->groupId, job->groupRoot);
            watch(job);
        }
    }

    bool save()
    {
        if (!readable || queue.isEmpty())
            return false;
        Array records;
        for (auto* job : std::as_const(jobs))
            records.append(job->save());
        const QByteArray data = protect(QJsonDocument(records).toJson(QJsonDocument::Compact), true);
        QSaveFile file(queue);
        storageOk = !data.isEmpty() && data.size() <= maxQueueBytes && file.open(QIODevice::WriteOnly)
            && file.write(data) == data.size() && file.commit();
        return storageOk;
    }

    DownloadTask folderTask(const QString& id) const
    {
        DownloadTask task;
        if (!id.isEmpty())
            for (auto* job : jobs)
                if (job->groupId == id)
                    task.append(job);
        return task;
    }

    void watch(Transfer* job)
    {
        jobs.append(job);
        connect(job, &Transfer::changed, this, [this, job] {
            QTimer::singleShot(0, this, &Manager::schedule);
            bool done = job->state == Transfer::Done;
            QString message = done ? job->name : job->name + u" · "_s + job->error;
            if (!job->groupId.isEmpty()) {
                const auto task = folderTask(job->groupId);
                if (task.running || task.waiting || (task.paused && !task.failed))
                    return;
                done = !task.failed;
                message = task.name() + u" · "_s + folderDetail(task, true);
            }
            if (!done || !popup.showing(job->taskId()))
                rpc.notify(u"winshun/notify"_s, {{u"toast"_s, true},
                    {u"title"_s, done ? (zh ? u"下载完成"_s : u"Download complete"_s) : (zh ? u"下载失败"_s : u"Download failed"_s)},
                    {u"text"_s, message}});
        });
    }

    Transfer* find(const QString& id) const
    {
        for (auto* job : jobs)
            if (job->id == id)
                return job;
        return nullptr;
    }

    void follow(Transfer* job)
    {
        if (!hostUi)
            return;
        // A new download starts a fresh group. Only an explicit restore
        // brings previously hidden paused rows back into the bulk controls.
        if (popupHidden) {
            popupRows.clear();
            popupHidden = false;
        }
        if (popupRows.isEmpty()) {
            for (const auto* current : std::as_const(jobs))
                if (current->state == Transfer::Running || current->state == Transfer::Queued)
                    popupRows.insert(current->taskId(), {});
        }
        popupRows.insert(job->taskId(), {});
    }

    void restorePopup()
    {
        if (popupHidden) {
            popupHidden = false;
            update();
        }
    }

    void refreshPopup(const QList<DownloadTask>& tasks)
    {
        using Popup = ProgressPopup;
        Popup::Model m;
        const auto now = clock.elapsed();
        qint64 next = 0;
        int active = 0, waiting = 0, paused = 0;
        qint64 speed = 0;
        qint64 received = 0;
        double fractions = 0;
        bool unknown = false;
        for (const auto& task : tasks) {
            auto it = popupRows.find(task.id());
            if (it == popupRows.end())
                continue;
            const bool done = task.state() == Transfer::Done;
            const bool failed = task.state() == Transfer::Failed;
            if (done || failed) {
                if (!it->dismiss)
                    it->dismiss = now + (done ? 3000 : 7000);
                if (popupHidden || it->dismiss <= now) {
                    popupRows.erase(it);
                    continue;
                }
            } else {
                active += task.state() == Transfer::Running;
                waiting += task.state() == Transfer::Queued;
                paused += task.state() == Transfer::Paused;
                speed += taskSpeed(task);
                unknown |= task.progress() < 0;
                fractions += task.progress();
                received += task.received;
            }
            if (popupHidden)
                continue;
            if (done || it->confirm <= now)
                it->confirm = 0;
            for (auto deadline : {it->dismiss, it->confirm})
                if (deadline && (!next || deadline < next))
                    next = deadline;
            Popup::Row row;
            row.id = task.id();
            row.folder = task.isFolder();
            row.name = task.name();
            row.status = row.folder ? folderLabel(task) : label(*task.files.first());
            row.detail = row.folder ? folderDetail(task, true) : detail(*task.files.first(), true);
            row.progress = task.progress();
            const auto action = done ? (row.folder ? Popup::Reveal : Popup::Open)
                : failed || task.state() == Transfer::Paused ? Popup::Resume : Popup::Pause;
            row.primary = {action, taskControl(task).value(u"text"_s).toString(), task.id()};
            if (done && !row.folder)
                row.auxiliary = {Popup::Reveal, revealFileAction().value(u"text"_s).toString(), task.id()};
            if (!done) {
                row.cancel = it->confirm
                    ? Popup::Button {Popup::Confirm, zh ? u"确认取消"_s : u"Confirm"_s, task.id()}
                    : Popup::Button {Popup::Cancel, zh ? u"取消"_s : u"Cancel"_s, task.id()};
            }
            m.rows.append(std::move(row));
        }
        const int unfinished = active + waiting + paused;
        m.details = zh ? u"详情"_s : u"Details"_s;
        m.history = zh ? u"下载历史"_s : u"History"_s;
        if (unfinished) {
            QStringList counts;
            if (active)
                counts << (zh ? u"%1 个下载中"_s : u"%1 active"_s).arg(active);
            if (waiting)
                counts << (zh ? u"%1 个等待"_s : u"%1 queued"_s).arg(waiting);
            if (paused)
                counts << (zh ? u"%1 个已暂停"_s : u"%1 paused"_s).arg(paused);
            const QString progress = unknown ? bytes(received)
                : QString::number(std::min(100., 100. * fractions / unfinished), 'f', 1) + u'%';
            const auto tip = title() + u" · "_s + counts.join(u" · "_s)
                + u"\n"_s + progress + u" · "_s + bytes(speed) + u"/s"_s;
            const bool resume = !active && !waiting;
            const auto bulk = resume ? (zh ? u"全部继续"_s : u"Resume all"_s)
                                     : (zh ? u"全部暂停"_s : u"Pause all"_s);
            tray.display({tip, title(), m.history, bulk, resume});
            if (unfinished > 1)
                m.bulk = {resume ? Popup::ResumeAll : Popup::PauseAll, bulk, {}};
        } else {
            tray.hide();
            popupHidden = false;
        }
        if (popupHidden)
            return;
        if (next)
            popupTimer.start(int(next - now));
        else
            popupTimer.stop();
        if (m.rows.isEmpty())
            return popup.hide();
        m.title = active ? (zh ? u"下载中 %1"_s : u"Downloading %1"_s).arg(active) : title();
        if (waiting)
            m.title += (zh ? u" · 等待中 %1"_s : u" · %1 queued"_s).arg(waiting);
        m.hide = zh ? u"收起"_s : u"Hide"_s;
        popup.display(std::move(m), look);
    }

    void popupAction(ProgressPopup::Action action, const QString& id)
    {
        using Popup = ProgressPopup;
        if (action == Popup::Hide) {
            popupHidden = true;
            for (auto& row : popupRows)
                row.confirm = 0;
            popupTimer.stop();
            popup.hide();
            return update();
        }
        if (action == Popup::History)
            return showHistory();
        if (action == Popup::PauseAll || action == Popup::ResumeAll) {
            for (auto* job : std::as_const(jobs)) {
                if (!popupRows.contains(job->taskId()))
                    continue;
                if (action == Popup::PauseAll && (job->state == Transfer::Running || job->state == Transfer::Queued))
                    job->pause();
                if (action == Popup::ResumeAll && job->state == Transfer::Paused)
                    job->state = Transfer::Queued;
                popupRows[job->taskId()].confirm = 0;
            }
            return schedule();
        }
        if (!popupRows.contains(id))
            return;
        if (action == Popup::Details)
            return operateTask(id, u"details"_s);
        if (action == Popup::Reveal)
            return operateTask(id, u"reveal"_s);
        if (action == Popup::Open)
            return operateTask(id, u"open"_s);
        auto& confirm = popupRows[id].confirm;
        if (action == Popup::Pause || action == Popup::Resume) {
            confirm = 0;
            return operateTask(id, action == Popup::Pause ? u"pause"_s : u"resume"_s);
        }
        const auto now = clock.elapsed();
        if (action == Popup::Cancel) {
            confirm = now + 4000;
            return refreshPopup(downloadTasks(jobs));
        }
        if (action != Popup::Confirm || confirm <= now || confirm - now > 4000 - int(GetDoubleClickTime()))
            return;
        confirm = 0;
        if (auto* job = find(id)) {
            if (job->state == Transfer::Done)
                return;
            if (job->state == Transfer::Running)
                job->pause();
            removeJob(job);
        } else {
            const auto task = folderTask(id);
            if (task.files.isEmpty() || task.state() == Transfer::Done)
                return;
            cancelFolder(task);
        }
        schedule();
    }

    void schedule()
    {
        int available = limit(u"parallel"_s, 2, 4);
        for (auto* job : std::as_const(jobs))
            available -= job->state == Transfer::Running;
        for (auto* job : std::as_const(jobs)) {
            if (available <= 0)
                break;
            if (job->state == Transfer::Queued) {
                job->start(limit(u"connections"_s, 32, 32), zh);
                --available;
            }
        }
        save();
        update();
        rpc.notify(u"winshun/refresh"_s);
    }

    QString guideMarker() const { return QFileInfo(queue).absolutePath() + u"/browser-intro-v1"_s; }

    void rememberIntro()
    {
        QFile marker(guideMarker());
        if (!marker.exists() && marker.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            marker.close();
    }

    QString browserStatus() const
    {
        if (!browserError.isEmpty())
            return browserError;
        if (!browser.active())
            return zh ? u"请在插件设置中开启「连接浏览器」"_s : u"Enable Connect browsers in plugin settings."_s;
        if (browserTimeout.isActive())
            return zh ? u"浏览器已连接"_s : u"Browser connected"_s;
        return zh ? u"等待浏览器扩展连接"_s : u"Waiting for browser extension"_s;
    }

    void configureBrowser()
    {
        const auto previous = setup.sessionKey();
        browserError.clear();
        if (settings.value(u"browserIntegration"_s).toBool() && !queue.isEmpty())
            browserError = setup.start(QFileInfo(queue).absolutePath(), zh);
        else
            setup.stop();
        if (previous != setup.sessionKey())
            browserTimeout.stop();
        const auto error = browser.configure(setup.sessionKey(), zh);
        if (!error.isEmpty()) {
            browserError = error;
            setup.stop();
        }
    }

    void showSetup()
    {
        if (!hostUi)
            return notice(browserStatus());
        configureBrowser();
        update();
        if (!setup.ready())
            return notice(browserStatus(), !browserError.isEmpty());
        setupOpen = true;
        rpc.tool(u"ui_open"_s, setup.guide(zh, browserStatus()), [this](const QJsonValue&, const QString& error) {
            if (!error.isEmpty()) {
                setupOpen = false;
                return notice(error);
            }
            rememberIntro();
        });
    }

    QString add(const QString& text, const QString& destination, qint64 browserSize = -2, bool video = false)
    {
        const auto link = parseLink(text);
        if (link.isEmpty())
            return zh ? u"请输入有效的 HTTP 或 HTTPS 下载链接"_s : u"Enter a valid HTTP or HTTPS link"_s;
        GitHubFolder folder;
        const bool github = parseGitHubFolder(link, folder);
        const QUrl target = github && folder.blob ? gitHubRawUrl(folder, folder.path) : link;
        if (destination == QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)
            && !destination.isEmpty() && !QFileInfo::exists(destination))
            QDir().mkdir(destination);
        if (!QDir::isAbsolutePath(destination) || !QFileInfo(destination).isDir())
            return zh ? u"请选择已有的保存文件夹"_s : u"Choose an existing folder"_s;
        if (github && !folder.blob) {
            if (folderFetch)
                return zh ? u"正在读取另一个 GitHub 文件夹，请稍后再试"_s : u"Another GitHub folder is loading. Try again shortly."_s;
            expandGitHub(folder, destination);
            return {};
        }
        for (const auto* job : std::as_const(jobs))
            if (job->url == target && QDir(job->folder) == QDir(destination))
                return zh ? u"此链接已在任务列表中"_s : u"This link is already in the queue"_s;
        if (jobs.size() >= maxJobs)
            return zh ? u"下载列表已满，请先清理完成记录"_s : u"The download list is full. Clear completed entries first."_s;
        auto* added = new Transfer(target, destination, this);
        added->browserSize = browserSize;
        added->video = video;
        watch(added);
        if (!save()) {
            delete jobs.takeLast();
            return zh ? u"无法保存任务，请检查插件数据目录"_s : u"Cannot save the queue in the plugin data folder"_s;
        }
        follow(added);
        schedule();
        return browserSize >= -1 && added->state == Transfer::Failed ? added->error : QString();
    }

    struct FolderFetch {
        GitHubDirectoryListing listing;
        QString destination;
        Http* http = nullptr;
        QByteArray body;
        int status = 0;
    };

    void stopGitHub()
    {
        if (folderFetch && folderFetch->http) {
            folderFetch->http->cancel();
            folderFetch->http->deleteLater();
        }
        folderFetch.reset();
    }

    void expandGitHub(const GitHubFolder& folder, const QString& destination)
    {
        folderFetch.emplace(FolderFetch {GitHubDirectoryListing(folder), destination});
        notice(zh ? u"正在读取 GitHub 文件夹…"_s : u"Reading the GitHub folder…"_s, false);
        fetchGitHubPage(true);
    }

    void fetchGitHubPage(bool api)
    {
        auto& fetch = *folderFetch;
        fetch.status = 0;
        fetch.body.clear();
        auto* http = fetch.http = new Http(this);
        connect(http, &Http::headers, this, [this](int status) { folderFetch->status = status; });
        connect(http, &Http::data, this, [this, api](QByteArrayView bytes) {
            if (folderFetch->body.size() + bytes.size() > 16 * 1024 * 1024) {
                folderFetch->http->cancel();
                return finishGitHubPage(api, 0, true);
            }
            folderFetch->body.append(bytes.data(), bytes.size());
        });
        connect(http, &Http::finished, this, [this, api](unsigned long error) { finishGitHubPage(api, error, false); });
        if (api)
            http->getJson(gitHubApiUrl(fetch.listing.folder()), settings.value(u"githubToken"_s).toString().trimmed());
        else
            http->getJson(fetch.listing.nextUrl());
    }

    void folderIssue(const QString& text, bool error = true)
    {
        // A launcher action has already hidden the search bar by this point.
        if (visible)
            return notice(text, error);
        rpc.notify(u"winshun/notify"_s, {{u"toast"_s, true},
            {u"title"_s, zh ? u"GitHub 文件夹"_s : u"GitHub folder"_s}, {u"text"_s, text}});
    }

    void finishGitHubPage(bool api, unsigned long error, bool oversized)
    {
        auto& fetch = *folderFetch;
        std::exchange(fetch.http, nullptr)->deleteLater();
        const int status = fetch.status;
        const bool success = !error && status == 200;
        QVector<GitHubFile> files;
        auto result = oversized ? GitHubError::Truncated : GitHubError::BadJson;
        if (success && !oversized)
            result = api ? parseGitHubTree(fetch.body, fetch.listing.folder(), files) : fetch.listing.appendPage(fetch.body);

        // The API lists the entire repository. If it hits its quota or
        // size limit, walk just the requested public subtree. GitHub can
        // also resolve a branch containing slashes here. No API token.
        const bool incompleteTree = result == GitHubError::Truncated || result == GitHubError::Empty;
        if (api && (status == 403 || status == 429 || status == 404 || (success && incompleteTree))) {
            rpc.log(u"info"_s, u"GitHub tree API (HTTP %1, %2 bytes): reading the requested directory directly."_s
                .arg(status).arg(fetch.body.size()));
            return fetchGitHubPage(false);
        }
        if (!success) {
            stopGitHub();
            rpc.log(u"warn"_s, u"GitHub folder request failed: HTTP %1, network error %2"_s.arg(status).arg(error));
            if (status == 404)
                return folderIssue(zh ? u"找不到这个 GitHub 文件夹，请检查链接和访问权限"_s
                                 : u"GitHub folder not found. Check the link and access permissions."_s);
            if (status == 429 || status == 403)
                return folderIssue(zh ? u"GitHub 暂时拒绝访问，请稍后再试或在插件设置中填写 GitHub 令牌"_s
                                 : u"GitHub denied access. Retry later or add a GitHub token in plugin settings."_s);
            return folderIssue(zh ? u"无法读取 GitHub 文件夹，请检查链接、网络或代理"_s
                             : u"Could not read the GitHub folder. Check the link, network or proxy."_s);
        }
        if (result == GitHubError::Ok) {
            if (!api && !fetch.listing.nextUrl().isEmpty())
                return fetchGitHubPage(false);
            enqueueGitHub(fetch.listing.folder(), fetch.destination, api ? files : fetch.listing.files());
        } else if (result == GitHubError::TooMany) {
            folderIssue(zh ? u"文件或子目录太多，请选择更小的文件夹"_s : u"Too many files or folders. Choose a smaller folder."_s);
        } else if (result == GitHubError::Empty) {
            folderIssue(zh ? u"该 GitHub 文件夹没有可下载的文件"_s : u"No downloadable files in that GitHub folder"_s);
        } else {
            folderIssue(zh ? u"无法读取完整的 GitHub 文件清单，未添加下载任务"_s
                      : u"Could not read the complete GitHub folder listing. No downloads were added."_s);
        }
        stopGitHub();
    }

    void enqueueGitHub(const GitHubFolder& folder, const QString& destination, const QVector<GitHubFile>& files)
    {
        const auto root = safeName(folder.path.isEmpty() ? folder.repo : folder.path.section(u'/', -1));
        QList<QPair<QUrl, QString>> additions;
        QSet<QString> directories;
        for (const auto& file : files) {
            // A persisted URL must still pass the normal link parser on restart.
            if (parseLink(file.raw.toString(QUrl::FullyEncoded)).isEmpty())
                return folderIssue(zh ? u"文件链接过长，请选择其他目录"_s : u"A file URL is too long. Choose another folder."_s);
            auto parts = file.relPath.split(u'/');
            parts.removeLast();
            parts.prepend(root);
            QString target = destination;
            for (const auto& part : std::as_const(parts)) {
                const auto name = safeName(part);
                const QDir parent(target);
                target = parent.filePath(name);
                if (directories.contains(target))
                    continue;
                // Do not follow an existing link or junction while creating
                // subdirectories from an untrusted repository.
                const QFileInfo info(target);
                if (info.isSymLink() || info.isJunction() || !(info.isDir() || parent.mkdir(name)))
                    return folderIssue(zh ? u"无法创建保存目录，未添加下载任务"_s
                                     : u"Cannot create the destination folder. No downloads were added."_s);
                directories.insert(target);
            }
            const auto duplicate = std::find_if(jobs.cbegin(), jobs.cend(), [&](const Transfer* job) {
                return job->url == file.raw && QDir(job->folder) == QDir(target);
            });
            if (duplicate == jobs.cend())
                additions.emplaceBack(file.raw, target);
            else if (!(*duplicate)->groupId.isEmpty())
                return folderIssue(zh ? u"该目录已在下载列表中"_s : u"This folder is already in the queue."_s, false);
        }
        if (additions.isEmpty())
            return folderIssue(zh ? u"这些文件已在下载列表中"_s : u"These files are already in the queue."_s, false);
        if (jobs.size() + additions.size() > maxJobs)
            return folderIssue(zh ? u"下载列表空间不足，请先清理完成记录再试"_s : u"Not enough queue space. Clear completed entries first."_s);

        // Persist the whole batch before starting even the first transfer.
        const auto first = jobs.size();
        const auto groupId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto groupRoot = QDir(destination).filePath(root);
        for (const auto& [url, path] : std::as_const(additions)) {
            auto* job = new Transfer(url, path, this);
            job->groupId = groupId;
            job->groupRoot = groupRoot;
            watch(job);
        }
        if (!save()) {
            while (jobs.size() > first)
                delete jobs.takeLast();
            return folderIssue(zh ? u"无法保存下载任务，请检查插件数据目录"_s : u"Cannot save the queue in the plugin data folder."_s);
        }
        follow(jobs.at(first));
        schedule();
        notice(zh ? u"已添加 %1 个文件"_s.arg(additions.size()) : u"Added %1 file(s)"_s.arg(additions.size()), false);
    }

    QString label(const Transfer& job) const
    {
        switch (job.state) {
        case Transfer::Done: return zh ? u"已完成"_s : u"Complete"_s;
        case Transfer::Paused: return zh ? u"已暂停"_s : u"Paused"_s;
        case Transfer::Queued: return zh ? u"等待中"_s : u"Queued"_s;
        case Transfer::Failed: return zh ? u"失败"_s : u"Failed"_s;
        case Transfer::Running:
            if (job.total > 0)
                return QString::number(100.0 * double(job.received) / double(job.total), 'f', 1) + u'%';
            return zh ? u"下载中"_s : u"Active"_s;
        }
        return {};
    }

    QString detail(const Transfer& job, bool compact = false) const
    {
        if (compact && job.state == Transfer::Queued && !job.received)
            return job.browserSize > 0 ? bytes(job.browserSize) + u" · "_s + job.url.host() : job.url.host();
        QString text = bytes(job.received);
        if (job.state == Transfer::Done)
            return text + u" · "_s + QDir::toNativeSeparators(job.folder);
        if (job.total > 0)
            text += u" / "_s + bytes(job.total);
        if (job.state == Transfer::Failed)
            return job.error + u" · "_s + text;
        if (job.state == Transfer::Running) {
            if (compact && job.total > 0)
                text = bytes(job.received) + u"/"_s + bytes(job.total);
            text += u" · %1/s"_s.arg(bytes(job.speed));
            text += (zh ? u" · %1 连接"_s : u" · %1 connections"_s).arg(job.connections());
            if (job.speed > 0 && job.total > job.received) {
                const auto seconds = 1 + (job.total - job.received - 1) / job.speed;
                text += (zh ? u" · 剩余 %1:%2"_s : u" · %1:%2 left"_s).arg(seconds / 60).arg(seconds % 60, 2, 10, u'0');
            }
        }
        if (job.state == Transfer::Paused && !job.resumable() && job.received)
            text += zh ? u" · 继续将从头下载"_s : u" · Will restart from zero"_s;
        return compact ? text : text + u" · "_s + job.url.host();
    }

    Object revealFileAction() const
    {
        return button(u"reveal"_s, zh ? u"打开所在目录"_s : u"Show in folder"_s, u"ph:folder-open"_s);
    }

    Object primary(const Transfer& job) const
    {
        if (job.state == Transfer::Done)
            return button(u"open"_s, zh ? u"打开文件"_s : u"Open file"_s, u"ph:arrow-square-out"_s);
        if (job.state == Transfer::Failed)
            return button(u"resume"_s, zh ? u"重试"_s : u"Retry"_s, u"ph:arrow-clockwise"_s);
        if (job.state == Transfer::Paused)
            return button(u"resume"_s, zh ? u"继续"_s : u"Resume"_s, u"ph:play"_s);
        return button(u"pause"_s, zh ? u"暂停"_s : u"Pause"_s, u"ph:pause"_s);
    }

    QString folderLabel(const DownloadTask& task) const
    {
        switch (task.state()) {
        case Transfer::Running: return QString::number(100. * task.progress(), 'f', 1) + u'%';
        case Transfer::Queued: return zh ? u"等待中"_s : u"Queued"_s;
        case Transfer::Paused: return zh ? u"已暂停"_s : u"Paused"_s;
        case Transfer::Failed: return zh ? u"有失败"_s : u"Failed"_s;
        case Transfer::Done: return zh ? u"已完成"_s : u"Complete"_s;
        }
        return {};
    }

    struct FolderRate {
        qint64 time, bytes, speed;
    };

    // Files can finish between ticks. Measure the change for the entire
    // folder, including files that have already left the active set.
    void sampleFolders(const QList<DownloadTask>& tasks)
    {
        const auto now = clock.elapsed();
        QHash<QString, FolderRate> next;
        for (const auto& task : tasks) {
            if (!task.isFolder() || !task.running)
                continue;
            auto rate = folderRates.value(task.id(), {now, task.received, 0});
            const auto elapsed = now - rate.time;
            if (elapsed >= 1000 || task.received < rate.bytes) {
                const auto delta = task.received - rate.bytes;
                rate = {now, task.received, elapsed > 0 && delta > 0 ? qint64(double(delta) * 1000. / elapsed) : 0};
            }
            next.insert(task.id(), rate);
        }
        folderRates.swap(next);
    }

    qint64 taskSpeed(const DownloadTask& task) const
    {
        const auto rate = folderRates.constFind(task.id());
        return rate == folderRates.cend() ? task.speed : rate->speed;
    }

    QString folderDetail(const DownloadTask& task, bool compact = false) const
    {
        QStringList parts;
        if (task.state() == Transfer::Done)
            parts << (zh ? u"%1 个文件"_s : u"%1 files"_s).arg(task.files.size());
        else
            parts << (zh ? u"已完成 %1/%2 个文件"_s : u"%1/%2 files complete"_s).arg(task.done).arg(task.files.size());
        if (task.failed)
            parts << (zh ? u"%1 个失败"_s : u"%1 failed"_s).arg(task.failed);
        if (task.paused && (task.running || task.waiting))
            parts << (zh ? u"%1 个暂停"_s : u"%1 paused"_s).arg(task.paused);
        if (task.running && taskSpeed(task) > 0)
            parts << bytes(taskSpeed(task)) + u"/s"_s;
        else
            parts << bytes(task.received);
        if (!compact && task.state() == Transfer::Done)
            parts << QDir::toNativeSeparators(task.files.first()->groupRoot);
        return parts.join(u" · "_s);
    }

    Object taskControl(const DownloadTask& task) const
    {
        if (!task.isFolder())
            return primary(*task.files.first());
        if (task.state() == Transfer::Done)
            return button(u"reveal"_s, zh ? u"打开目录"_s : u"Open folder"_s, u"ph:folder-open"_s);
        if (task.running || task.waiting)
            return button(u"pause"_s, zh ? u"暂停"_s : u"Pause"_s, u"ph:pause"_s);
        if (task.paused)
            return button(u"resume"_s, zh ? u"继续"_s : u"Resume"_s, u"ph:play"_s);
        return button(u"resume"_s, zh ? u"重试"_s : u"Retry"_s, u"ph:arrow-clockwise"_s);
    }

    Object detailsAction() const
    {
        return button(u"details"_s, zh ? u"详情"_s : u"Details"_s, u"ph:list"_s);
    }

    Object removeAction(const QString& id, bool done) const
    {
        const bool confirm = removing == id;
        return {{u"id"_s, confirm ? u"confirm"_s : u"remove"_s}, {u"icon"_s, u"ph:trash"_s}, {u"danger"_s, confirm},
            {u"text"_s, confirm ? (zh ? u"确认移除"_s : u"Confirm"_s) : QString()},
            {u"tooltip"_s, done ? (zh ? u"移除记录，保留文件"_s : u"Forget, keeping files"_s)
                                : (zh ? u"取消下载，保留已完成的文件"_s : u"Cancel and keep completed files"_s)}};
    }

    static QString tone(Transfer::State state)
    {
        return state == Transfer::Failed ? u"error"_s : state == Transfer::Done ? u"ok"_s
            : state == Transfer::Running ? u"accent"_s : u"muted"_s;
    }

    Object fileRow(const Transfer& job, bool history = false) const
    {
        const bool done = job.state == Transfer::Done;
        Array actions {primary(job)};
        if (done)
            actions.append(revealFileAction());
        if (!history && job.state != Transfer::Running && (!done || job.groupId.isEmpty()))
            actions.append(removeAction(job.id, done));
        QString name = job.name;
        if (!job.groupId.isEmpty())
            name = QDir(job.groupRoot).relativeFilePath(QDir(job.folder).filePath(job.name));
        return {{u"id"_s, job.id}, {u"title"_s, name},
            {u"subtitle"_s, done && !job.groupId.isEmpty() ? bytes(job.received) : detail(job)},
            {u"badge"_s, history ? QString() : label(job)}, {u"badgeTone"_s, tone(job.state)},
            {u"icon"_s, done ? u"ph:check-circle"_s : u"ph:download-simple"_s}, {u"actions"_s, actions}};
    }

    Array rows(const QList<DownloadTask>& tasks, bool history = false) const
    {
        Array list;
        for (const auto& task : tasks) {
            const bool done = task.state() == Transfer::Done;
            if (history && !done)
                continue;
            if (!task.isFolder()) {
                list.append(fileRow(*task.files.first(), history));
                continue;
            }
            Array actions {detailsAction(), taskControl(task)};
            if (!history)
                actions.append(removeAction(task.id(), done));
            list.append(Object {{u"id"_s, task.id()}, {u"title"_s, task.name()}, {u"subtitle"_s, folderDetail(task)},
                {u"badge"_s, history ? QString() : folderLabel(task)}, {u"badgeTone"_s, tone(task.state())},
                {u"icon"_s, u"ph:folder"_s}, {u"actions"_s, actions}});
        }
        return list;
    }

    void notice(const QString& text, bool error = true)
    {
        if (visible)
            rpc.tool(u"ui_update"_s, {{u"id"_s, u"main"_s},
                {u"notice"_s, Object {{u"text"_s, text}, {u"tone"_s, error ? u"error"_s : u"info"_s}}}});
        else
            rpc.notify(u"winshun/notify"_s, {{u"text"_s, text}});
    }

    void loadProxy()
    {
        if (queue.isEmpty())
            return;
        proxyPath = QFileInfo(queue).dir().filePath(u"proxy.dat"_s);
        QFile file(proxyPath);
        if (!file.exists())
            return;
        if (file.open(QIODevice::ReadOnly) && file.size() <= 256 * 1024) {
            auto saved = QJsonDocument::fromJson(protect(file.readAll(), false)).object();
            Proxy parsed;
            if (parsed.parse(saved, zh).isEmpty()) {
                proxyValues = saved;
                Proxy::current = parsed;
                return;
            }
        }
        Proxy::current.fallback = Proxy::Blocked;
    }

    void proxyMessage(const QString& text, bool error = true)
    {
        rpc.tool(u"ui_update"_s, {{u"id"_s, u"proxy"_s}, {u"notice"_s, Object {
            {u"text"_s, text}, {u"tone"_s, error ? u"error"_s : u"info"_s}}}});
    }

    void showProxy()
    {
        if (proxyOpen) {
            rpc.tool(u"ui_update"_s, {{u"id"_s, u"proxy"_s}, {u"activate"_s, true}});
            return;
        }
        auto input = [this](QString key, QString label, QString hint) {
            const bool secret = key == u"password";
            return Object {{u"type"_s, u"input"_s}, {u"id"_s, key}, {u"label"_s, label},
                {u"placeholder"_s, hint}, {u"password"_s, secret}, {u"fill"_s, true},
                {u"value"_s, secret ? QString() : proxyValues.value(key).toString()}};
        };
        auto choice = [this](QString key, QString label, QString fallback, Array options) {
            return Object {{u"type"_s, u"choice"_s}, {u"id"_s, key}, {u"label"_s, label},
                {u"options"_s, options}, {u"fill"_s, true}, {u"value"_s, proxyValues.value(key).toString(fallback)}};
        };
        auto row = [](Object first, Object second) {
            return Object {{u"type"_s, u"row"_s}, {u"children"_s, Array {first, second}}};
        };
        const auto optional = zh ? u"可选"_s : u"Optional"_s;
        const bool saved = !Proxy::current.password.isEmpty();
        Array body {
            row(choice(u"mode"_s, zh ? u"默认连接方式"_s : u"Default connection"_s, u"system"_s, {
                    Object {{u"value"_s, u"system"_s}, {u"title"_s, zh ? u"跟随系统代理"_s : u"System proxy"_s}},
                    Object {{u"value"_s, u"direct"_s}, {u"title"_s, zh ? u"直接连接"_s : u"Direct"_s}},
                    Object {{u"value"_s, u"proxy"_s}, {u"title"_s, zh ? u"使用代理"_s : u"Use proxy"_s}}}),
                choice(u"protocol"_s, zh ? u"代理协议"_s : u"Protocol"_s, u"http"_s, {
                    Object {{u"value"_s, u"http"_s}, {u"title"_s, u"HTTP"_s}},
                    Object {{u"value"_s, u"socks5"_s}, {u"title"_s, u"SOCKS5"_s}}})),
            row(input(u"host"_s, zh ? u"代理地址"_s : u"Proxy host"_s, u"127.0.0.1"_s),
                input(u"port"_s, zh ? u"端口"_s : u"Port"_s, u"7890"_s)),
            row(input(u"user"_s, zh ? u"用户名"_s : u"Username"_s, optional),
                input(u"password"_s, zh ? u"密码"_s : u"Password"_s,
                    saved ? (zh ? u"留空保留原密码"_s : u"Leave blank to keep"_s) : optional))};
        if (saved)
            body.append(Object {{u"type"_s, u"checkbox"_s}, {u"id"_s, u"forget"_s},
                {u"label"_s, zh ? u"清除已保存的密码"_s : u"Forget saved password"_s}});
        body.append(input(u"via"_s, zh ? u"使用代理的域名"_s : u"Proxied domains"_s, u"github.com, *.githubusercontent.com"_s));
        body.append(input(u"bypass"_s, zh ? u"直连域名"_s : u"Direct domains"_s, u"*.aliyuncs.com, localhost"_s));
        body.append(input(u"testUrl"_s, zh ? u"测试网址"_s : u"Test URL"_s, u"https://example.com/"_s));
        const Array buttons {
            button(u"test"_s, zh ? u"测试连接"_s : u"Test connection"_s, u"ph:globe"_s),
            button(u"save"_s, zh ? u"保存"_s : u"Save"_s, u"ph:check"_s, true)};
        proxyOpen = true;
        rpc.tool(u"ui_open"_s, {{u"id"_s, u"proxy"_s}, {u"title"_s, zh ? u"网络代理"_s : u"Network proxy"_s},
            {u"icon"_s, u"ph:globe"_s}, {u"width"_s, 560}, {u"height"_s, 600}, {u"minWidth"_s, 410},
            {u"body"_s, body}, {u"footer"_s, Object {{u"actions"_s, buttons}}}},
            [this](const QJsonValue&, const QString& reason) {
                if (!reason.isEmpty()) {
                    proxyOpen = false;
                    notice(reason);
                } else if (Proxy::current.fallback == Proxy::Blocked) {
                    proxyMessage(zh ? u"代理配置无法读取，请重新设置后保存"_s : u"Cannot read proxy settings. Configure and save again."_s);
                }
            });
    }

    void stopTest()
    {
        if (auto* test = std::exchange(proxyTest, nullptr)) {
            test->cancel();
            test->deleteLater();
        }
    }

    void proxyEvent(const Object& p)
    {
        const auto type = p.value(u"type"_s).toString();
        if (type == u"close") {
            stopTest();
            proxyOpen = false;
            return;
        }
        const auto id = p.value(u"id"_s).toString();
        if (type != u"click" || (id != u"test" && id != u"save"))
            return;
        stopTest();
        auto values = p.value(u"values"_s).toObject();
        const auto target = values.take(u"testUrl"_s).toString().trimmed();
        const bool forget = values.take(u"forget"_s).toBool();
        if (!forget && values.value(u"password"_s).toString().isEmpty() && !Proxy::current.password.isEmpty()) {
            for (const auto& key : {u"host"_s, u"port"_s, u"user"_s, u"protocol"_s}) {
                if (values.value(key) != proxyValues.value(key))
                    return proxyMessage(zh ? u"代理或用户名已更改，请重新输入密码或清除原密码"_s
                                           : u"Proxy or username changed. Re-enter or forget the saved password."_s);
            }
            values.insert(u"password"_s, Proxy::current.password);
        }
        Proxy next;
        const auto why = next.parse(values, zh);
        if (!why.isEmpty())
            return proxyMessage(why);
        if (id == u"test") {
            const auto url = parseLink(target.isEmpty() ? u"https://example.com/"_s : target);
            if (url.isEmpty())
                return proxyMessage(zh ? u"请输入 HTTP 或 HTTPS 测试网址"_s : u"Enter an HTTP or HTTPS test URL"_s);
            proxyTest = new Http(this, next);
            const auto start = clock.elapsed();
            connect(proxyTest, &Http::headers, this, [this, start](int status) {
                const auto route = proxyTest->routeName(zh);
                stopTest();
                if (status >= 200 && status < 300)
                    proxyMessage((zh ? u"%1 · 连接成功 %2 毫秒"_s : u"%1 · Connected in %2 ms"_s).arg(route).arg(clock.elapsed() - start), false);
                else
                    proxyMessage(route + u" · HTTP "_s + QString::number(status));
            });
            connect(proxyTest, &Http::finished, this, [this](DWORD) {
                const auto route = proxyTest->routeName(zh);
                stopTest();
                proxyMessage(route + (zh ? u" · 连接失败，请检查代理和测试网址"_s : u" · Failed. Check your proxy and URL."_s));
            });
            proxyMessage(zh ? u"正在测试连接…"_s : u"Testing connection…"_s, false);
            proxyTest->get(url, u"0-0"_s);
            return;
        }
        const auto encrypted = protect(QJsonDocument(values).toJson(QJsonDocument::Compact), true);
        QSaveFile file(proxyPath);
        if (proxyPath.isEmpty() || encrypted.isEmpty() || !file.open(QIODevice::WriteOnly)
            || file.write(encrypted) != encrypted.size() || !file.commit())
            return proxyMessage(zh ? u"无法保存代理设置"_s : u"Could not save proxy settings"_s);
        Proxy::current = next;
        proxyValues = values;
        proxyOpen = false;
        rpc.tool(u"ui_close"_s, {{u"id"_s, u"proxy"_s}});
        notice(zh ? u"代理设置已保存，新建和继续下载的任务将使用新设置"_s : u"Proxy saved for new and resumed downloads"_s, false);
    }

    Object detailsContent(const DownloadTask& task) const
    {
        Array files;
        for (const auto* job : task.files)
            files.append(fileRow(*job));
        const auto control = taskControl(task);
        const bool done = task.state() == Transfer::Done;
        const auto summary = folderLabel(task) + u" · "_s + folderDetail(task, true);
        const bool confirm = removing == task.id();
        return {
            {u"summary"_s, Object {{u"text"_s, summary}}},
            {u"progress"_s, Object {{u"value"_s, task.progress()},
                {u"tone"_s, done ? u"ok"_s : task.failed ? u"warn"_s : u"busy"_s}}},
            {u"files"_s, Object {{u"items"_s, files}}},
            {u"toggle"_s, Object {{u"text"_s, control.value(u"text"_s)}, {u"icon"_s, control.value(u"icon"_s)}, {u"visible"_s, !done}}},
            {u"cancel"_s, Object {{u"visible"_s, !done && !confirm}}},
            {u"confirmCancel"_s, Object {{u"visible"_s, !done && confirm}}}
        };
    }

    void showDetails(const DownloadTask& task)
    {
        if (!hostUi)
            return notice(zh ? u"当前宿主不支持下载窗口"_s : u"The host does not support download windows."_s);
        const auto id = task.id();
        if (detailsId == id) {
            rpc.tool(u"ui_update"_s, {{u"id"_s, u"details"_s}, {u"activate"_s, true}});
            return;
        }
        detailsId = id;
        lastDetails = detailsContent(task);
        const auto node = [&](const QString& key, const QString& type, Object fields = {}) {
            auto item = lastDetails.value(key).toObject();
            item.insert(u"id"_s, key);
            item.insert(u"type"_s, type);
            for (auto it = fields.cbegin(); it != fields.cend(); ++it)
                item.insert(it.key(), it.value());
            return item;
        };
        const Array body {
            node(u"summary"_s, u"text"_s, {{u"variant"_s, u"title"_s}}),
            node(u"progress"_s, u"progress"_s),
            node(u"files"_s, u"list"_s, {{u"fill"_s, true}, {u"searchable"_s, true},
                {u"searchPlaceholder"_s, zh ? u"搜索文件名或子目录"_s : u"Search files or subfolders"_s}})
        };
        const Array actions {
            button(u"reveal"_s, zh ? u"打开目录"_s : u"Open folder"_s, u"ph:folder-open"_s),
            node(u"toggle"_s, u"button"_s),
            node(u"cancel"_s, u"button"_s, {{u"text"_s, zh ? u"取消下载"_s : u"Cancel"_s}, {u"icon"_s, u"ph:x"_s}}),
            node(u"confirmCancel"_s, u"button"_s, {{u"text"_s, zh ? u"确认取消"_s : u"Confirm cancel"_s},
                {u"icon"_s, u"ph:x"_s}, {u"variant"_s, u"danger"_s}})
        };
        rpc.tool(u"ui_open"_s, {{u"id"_s, u"details"_s}, {u"title"_s, task.name()},
            {u"icon"_s, u"ph:folder"_s}, {u"width"_s, 824}, {u"height"_s, 556},
            {u"minWidth"_s, 540}, {u"minHeight"_s, 340}, {u"scrollable"_s, false},
            {u"body"_s, body}, {u"footer"_s, Object {{u"actions"_s, actions}}}},
            [this, id](const QJsonValue&, const QString& error) {
                if (!error.isEmpty() && detailsId == id) {
                    detailsId.clear();
                    lastDetails = {};
                    folderIssue(error);
                }
            });
    }

    void updateDetails(const DownloadTask& task)
    {
        const auto content = detailsContent(task);
        Object patch;
        for (auto it = content.cbegin(); it != content.cend(); ++it)
            if (lastDetails.value(it.key()) != it.value())
                patch.insert(it.key(), it.value());
        if (!patch.isEmpty()) {
            lastDetails = content;
            rpc.tool(u"ui_update"_s, {{u"id"_s, u"details"_s}, {u"patch"_s, patch}});
        }
    }

    void closeDetails()
    {
        detailsId.clear();
        lastDetails = {};
        rpc.tool(u"ui_close"_s, {{u"id"_s, u"details"_s}});
    }

    void detailsEvent(const Object& p)
    {
        const auto type = p.value(u"type"_s).toString();
        const auto id = p.value(u"id"_s).toString();
        if (type == u"close") {
            detailsId.clear();
            lastDetails = {};
            removing.clear();
            return update();
        }
        if (detailsId.isEmpty())
            return;
        if (type == u"click") {
            const auto task = folderTask(detailsId);
            if (task.files.isEmpty())
                return;
            if (id == u"reveal")
                return operateTask(detailsId, id);
            if (task.state() == Transfer::Done)
                return;
            if (id == u"toggle")
                return operateTask(detailsId, taskControl(task).value(u"id"_s).toString());
            if (id == u"cancel")
                return operateTask(detailsId, u"remove"_s);
            if (id == u"confirmCancel" && removing == detailsId)
                return operateTask(detailsId, u"confirm"_s);
        } else if (type == u"activate" || type == u"itemAction" || type == u"rowAction") {
            auto* job = find(p.value(u"item"_s).toObject().value(u"id"_s).toString());
            if (job && job->groupId == detailsId)
                operate(job, type == u"activate" ? primary(*job).value(u"id"_s).toString() : p.value(u"action"_s).toString());
        }
    }

    void showHistory()
    {
        if (historyOpen) {
            rpc.tool(u"ui_update"_s, {{u"id"_s, u"history"_s}, {u"activate"_s, true}});
            return;
        }
        lastHistory = rows(downloadTasks(jobs), true);
        historyOpen = true;
        const Object list {{u"type"_s, u"list"_s}, {u"id"_s, u"completed"_s}, {u"fill"_s, true},
            {u"searchable"_s, true}, {u"searchPlaceholder"_s, zh ? u"搜索文件或文件夹"_s : u"Search files or folders"_s},
            {u"emptyText"_s, zh ? u"暂无下载记录"_s : u"No downloads yet"_s}, {u"items"_s, lastHistory}};
        rpc.tool(u"ui_open"_s, {{u"id"_s, u"history"_s}, {u"title"_s, zh ? u"下载历史"_s : u"Download history"_s},
            {u"icon"_s, u"ph:clock-counter-clockwise"_s}, {u"width"_s, 660}, {u"height"_s, 480},
            {u"minWidth"_s, 480}, {u"scrollable"_s, false}, {u"body"_s, Array {list}}},
            [this](const QJsonValue&, const QString& error) {
                if (!error.isEmpty()) {
                    historyOpen = false;
                    notice(error);
                }
            });
    }

    void show()
    {
        if (!hostUi) {
            notice(zh ? u"当前宿主不支持下载窗口"_s : u"The host does not support download windows"_s);
            return;
        }
        if (visible) {
            rpc.tool(u"ui_update"_s, {{u"id"_s, u"main"_s}, {u"activate"_s, true}});
            return;
        }
        const Array addRow {
            Object {{u"type"_s, u"input"_s}, {u"id"_s, u"url"_s}, {u"fill"_s, true}, {u"clearable"_s, true}, {u"maxLength"_s, 8192},
                {u"placeholder"_s, zh ? u"粘贴文件或 GitHub 目录链接，回车下载"_s : u"Paste a file or GitHub folder URL and press Enter"_s}},
            button(u"add"_s, zh ? u"开始下载"_s : u"Download"_s, u"ph:download-simple"_s, true)};
        auto restore = button(u"showPopup"_s, zh ? u"显示浮窗"_s : u"Show popup"_s, u"ph:picture-in-picture"_s);
        restore.insert(u"disabled"_s, !popupHidden);
        const Array body {
            Object {{u"type"_s, u"row"_s}, {u"children"_s, addRow}},
            Object {{u"type"_s, u"folder"_s}, {u"id"_s, u"folder"_s}, {u"label"_s, zh ? u"保存到"_s : u"Save to"_s},
                {u"value"_s, QDir::toNativeSeparators(folder())}},
            Object {{u"type"_s, u"row"_s}, {u"children"_s, Array {
                Object {{u"type"_s, u"text"_s}, {u"id"_s, u"summary"_s}, {u"fill"_s, true}, {u"variant"_s, u"title"_s}},
                restore,
                button(u"history"_s, zh ? u"下载历史"_s : u"Download history"_s, u"ph:clock-counter-clockwise"_s),
                button(u"setup"_s, zh ? u"连接浏览器"_s : u"Connect browser"_s, u"ph:globe"_s)}}},
            Object {{u"type"_s, u"progress"_s}, {u"id"_s, u"bar"_s}, {u"tone"_s, u"busy"_s}, {u"visible"_s, false}},
            Object {{u"type"_s, u"list"_s}, {u"id"_s, u"jobs"_s}, {u"fill"_s, true}, {u"items"_s, rows(downloadTasks(jobs))},
                {u"emptyText"_s, zh ? u"暂无任务，粘贴链接后按回车开始下载"_s : u"No tasks. Paste a link and press Enter to start."_s}}};
        const Array buttons {
            button(u"proxy"_s, zh ? u"网络代理"_s : u"Network proxy"_s, u"ph:globe"_s),
            button(u"pauseAll"_s, zh ? u"全部暂停"_s : u"Pause all"_s, u"ph:pause"_s),
            button(u"resumeAll"_s, zh ? u"全部继续"_s : u"Resume all"_s, u"ph:play"_s),
            button(u"clear"_s, zh ? u"清除已完成记录"_s : u"Clear completed"_s, u"ph:broom"_s)};
        visible = true;
        rpc.tool(u"ui_open"_s, {{u"id"_s, u"main"_s}, {u"title"_s, zh ? u"下载任务"_s : u"Download queue"_s}, {u"icon"_s, u"ph:download-simple"_s},
            {u"width"_s, 760}, {u"height"_s, 560}, {u"minWidth"_s, 600}, {u"minHeight"_s, 400}, {u"scrollable"_s, false},
            {u"focus"_s, u"url"_s}, {u"body"_s, body}, {u"footer"_s, Object {{u"actions"_s, buttons}}}},
            [this](const QJsonValue&, const QString& reason) {
                if (!reason.isEmpty()) {
                    visible = false;
                    notice(reason);
                } else {
                    update();
                }
            });
    }

    void cancelFolder(const DownloadTask& task)
    {
        const auto id = task.id();
        // Pause the complete batch first. The scheduler must not start the
        // next child while other partial files are being discarded.
        for (auto* job : task.files)
            if (job->state == Transfer::Running || job->state == Transfer::Queued)
                job->pause();
        int kept = 0;
        jobs.removeIf([&](Transfer* job) {
            if (job->groupId != id)
                return false;
            if (!job->discard()) {
                ++kept;
                return false;
            }
            delete job;
            return true;
        });
        if (kept) {
            const auto message = (zh ? u"%1 个临时文件已变化或被占用，对应任务已保留"_s
                                     : u"Kept %1 tasks because their partial files changed or are in use."_s).arg(kept);
            if (detailsId == id)
                rpc.tool(u"ui_update"_s, {{u"id"_s, u"details"_s},
                    {u"notice"_s, Object {{u"text"_s, message}, {u"tone"_s, u"error"_s}}}});
            else
                folderIssue(message);
        } else {
            popupRows.remove(id);
        }
        removing.clear();
    }

    void operateTask(const QString& id, const QString& action)
    {
        if (auto* job = find(id)) {
            if (action != u"select" && job->groupId.isEmpty())
                operate(job, action == u"activate" ? primary(*job).value(u"id"_s).toString() : action);
            return;
        }
        const auto task = folderTask(id);
        if (task.files.isEmpty())
            return;
        if (action == u"details" || action == u"default" || action == u"activate" || action == u"select")
            return showDetails(task);
        if (action == u"reveal") {
            const auto path = task.files.first()->groupRoot;
            if (!QFileInfo(path).isDir())
                return folderIssue(zh ? u"找不到下载目录"_s : u"Download folder not found."_s);
            rpc.tool(u"open_item"_s, {{u"path"_s, path}},
                [this](const QJsonValue&, const QString& error) { if (!error.isEmpty()) folderIssue(error); });
            return;
        }
        if (action == u"remove" && task.state() != Transfer::Done) {
            removing = id;
            const auto text = zh ? u"确认取消后会删除未完成的临时文件，已下载的文件会保留"_s
                                 : u"Confirm to discard partial downloads. Completed files will be kept."_s;
            if (detailsId == id)
                rpc.tool(u"ui_update"_s, {{u"id"_s, u"details"_s}, {u"notice"_s, Object {{u"text"_s, text}}}});
            else
                notice(text, false);
            return update();
        }
        if ((action == u"confirm" && removing == id) || (action == u"remove" && task.state() == Transfer::Done)) {
            cancelFolder(task);
        } else if (action == u"pause" || action == u"resume") {
            for (auto* job : task.files) {
                if (action == u"pause" && (job->state == Transfer::Running || job->state == Transfer::Queued))
                    job->pause();
                if (action == u"resume" && (job->state == Transfer::Paused || job->state == Transfer::Failed)) {
                    job->state = Transfer::Queued;
                    follow(job);
                }
            }
        } else {
            return;
        }
        removing.clear();
        schedule();
    }

    void listEvent(const Object& p)
    {
        const auto type = p.value(u"type"_s).toString();
        const auto id = p.value(u"item"_s).toObject().value(u"id"_s).toString();
        if (type == u"activate" || type == u"select")
            operateTask(id, type);
        else if (type == u"itemAction" || type == u"rowAction")
            operateTask(id, p.value(u"action"_s).toString());
    }

    void clearCompleted()
    {
        for (const auto& task : downloadTasks(jobs)) {
            // Finished files still belong to a partially downloaded folder.
            if (task.state() == Transfer::Done) {
                popupRows.remove(task.id());
                for (auto* job : task.files) {
                    jobs.removeOne(job);
                    delete job;
                }
            }
        }
    }

    void removeJob(Transfer* job)
    {
        if (!job->discard())
            return notice(zh ? u"临时文件已变化或被占用，未移除"_s : u"Partial file changed or in use. Task kept."_s);
        if (removing == job->id)
            removing.clear();
        if (job->groupId.isEmpty() || folderTask(job->groupId).files.size() == 1)
            popupRows.remove(job->taskId());
        jobs.removeOne(job);
        delete job;
    }

    void operate(Transfer* job, const QString& action)
    {
        if (!job)
            return;
        if (action == u"open") {
            if (job->state != Transfer::Done)
                return;
            const auto path = QDir(job->folder).filePath(job->name);
            const auto report = [this](const QString& error) {
                rpc.notify(u"winshun/notify"_s, {{u"toast"_s, true}, {u"title"_s,
                    zh ? u"无法打开文件"_s : u"Cannot open file"_s}, {u"text"_s, error}});
            };
            if (!QFileInfo(path).isFile())
                return report(zh ? u"文件已移动或删除"_s : u"The file was moved or deleted."_s);
            rpc.tool(u"open_item"_s, {{u"path"_s, path}},
                [report](const QJsonValue&, const QString& error) { if (!error.isEmpty()) report(error); });
            return;
        }
        if (action == u"reveal" && job->state == Transfer::Done) {
            rpc.tool(u"show_in_folder"_s, {{u"path"_s, QDir(job->folder).filePath(job->name)}},
                [this](const QJsonValue&, const QString& error) { if (!error.isEmpty()) notice(error); });
            return;
        }
        if (action == u"pause" && (job->state == Transfer::Running || job->state == Transfer::Queued))
            job->pause();
        else if (action == u"resume" && (job->state == Transfer::Paused || job->state == Transfer::Failed)) {
            job->state = Transfer::Queued;
            follow(job);
        } else if (action == u"remove" && job->state != Transfer::Running && job->state != Transfer::Done) {
            removing = job->id;
            notice(zh ? u"再次确认会移除任务和临时文件"_s : u"Confirm to remove this task and its partial file"_s, false);
            update();
            return;
        } else if ((action == u"confirm" && removing == job->id) || (action == u"remove" && job->state == Transfer::Done)) {
            removeJob(job);
        } else {
            return;
        }
        removing.clear();
        schedule();
    }

    void event(const QString& method, const Object& p)
    {
        if (method == u"settingsChanged") {
            settings = p.value(u"settings"_s).toObject();
            configureBrowser();
            schedule();
            return;
        }
        if (method == u"appearance") {
            zh = p.value(u"locale"_s).toString() == u"zh";
            look = p.value(u"nativeLook"_s).toObject();
            refreshPopup(downloadTasks(jobs));
        }
        if (method == u"ui/event" && p.value(u"windowId"_s).toString() == u"proxy")
            return proxyEvent(p);
        if (method == u"ui/event" && p.value(u"windowId"_s).toString() == u"details")
            return detailsEvent(p);
        if (method == u"ui/event" && p.value(u"windowId"_s).toString() == u"history") {
            if (p.value(u"type"_s).toString() == u"close") {
                historyOpen = false;
                lastHistory = {};
            } else {
                listEvent(p);
            }
            return;
        }
        if (method == u"ui/event" && p.value(u"windowId"_s).toString() == u"setup") {
            if (p.value(u"type"_s).toString() == u"close")
                setupOpen = false;
            return;
        }
        if (method != u"ui/event" || p.value(u"windowId"_s).toString() != u"main")
            return;
        const auto type = p.value(u"type"_s).toString();
        const auto id = p.value(u"id"_s).toString();
        if (type == u"close") {
            visible = false;
            removing.clear();
        } else if (type == u"itemAction" || type == u"rowAction" || type == u"activate" || type == u"select") {
            listEvent(p);
        } else if ((type == u"submit" && id == u"url") || (type == u"click" && id == u"add")) {
            const auto values = p.value(u"values"_s).toObject();
            const auto why = add(values.value(u"url"_s).toString(), QDir::fromNativeSeparators(values.value(u"folder"_s).toString(folder())));
            if (!why.isEmpty())
                return notice(why);
            rpc.tool(u"ui_update"_s, {{u"id"_s, u"main"_s}, {u"values"_s, Object {{u"url"_s, QString()}}}, {u"focus"_s, u"url"_s}});
        } else if (type == u"click" && id == u"showPopup") {
            restorePopup();
        } else if (type == u"click" && id == u"history") {
            showHistory();
        } else if (type == u"click" && id == u"proxy") {
            showProxy();
        } else if (type == u"click" && id == u"setup") {
            showSetup();
        } else if (type == u"click") {
            if (id == u"clear")
                clearCompleted();
            for (auto* job : std::as_const(jobs)) {
                if (id == u"pauseAll" && (job->state == Transfer::Running || job->state == Transfer::Queued))
                    job->pause();
                if (id == u"resumeAll" && job->state == Transfer::Paused) {
                    job->state = Transfer::Queued;
                    follow(job);
                }
            }
            removing.clear();
            schedule();
        }
    }

    Object query(const Object& p) const
    {
        const auto text = p.value(u"text"_s).toString().trimmed();
        const auto link = parseLink(text);
        const bool interactive = p.value(u"source"_s).toString() != u"command";
        const bool direct = p.value(u"trigger"_s) == u"regex"_s;
        Array items;
        if (!text.isEmpty()) {
            const bool valid = !link.isEmpty();
            GitHubFolder gh;
            const bool isFolder = valid && parseGitHubFolder(link, gh);
            if (direct && (!isFolder || gh.blob))
                return {{u"items"_s, items}};
            const QString title = !valid
                ? (zh ? u"请输入有效的 HTTP 或 HTTPS 链接"_s : u"Enter a valid HTTP or HTTPS link"_s)
                : isFolder && !gh.blob
                    ? (zh ? u"下载 GitHub 文件夹 "_s : u"Download GitHub folder "_s) + gh.repo + (gh.path.isEmpty() ? QString() : u"/"_s + gh.path)
                    : (zh ? u"下载 "_s : u"Download "_s) + fileName(isFolder ? gitHubRawUrl(gh, gh.path) : link);
            const QString dest = isFolder && !gh.blob
                ? QDir(folder()).filePath(safeName(gh.path.isEmpty() ? gh.repo : gh.path.section(u'/', -1)))
                : folder();
            Object item {{u"id"_s, u"add"_s}, {u"valid"_s, valid}, {u"icon"_s, u"ph:download-simple"_s},
                {u"title"_s, title}, {u"subtitle"_s, interactive && valid ? QDir::toNativeSeparators(dest) : QString()}};
            if (valid)
                item.insert(u"actions"_s, Array {Object {{u"id"_s, u"add"_s}, {u"title"_s, zh ? u"开始下载"_s : u"Download"_s}}});
            items.append(item);
        }
        if (direct)
            return {{u"items"_s, items}};
        items.append(Object {{u"id"_s, u"manage"_s}, {u"title"_s, title()}, {u"favorite"_s, true}, {u"icon"_s, u"ph:queue"_s},
            {u"actions"_s, Array {Object {{u"id"_s, u"manage"_s}, {u"title"_s, zh ? u"打开"_s : u"Open"_s}}}},
            {u"subtitle"_s, zh ? u"新建下载，查看进度和历史记录"_s : u"New download, progress and history"_s}});
        if (interactive && text.isEmpty()) {
            for (const auto& task : downloadTasks(jobs)) {
                if (items.size() >= p.value(u"limit"_s).toInt(200))
                    break;
                const auto action = [](const Object& control) {
                    return Object {{u"id"_s, control.value(u"id"_s)}, {u"title"_s, control.value(u"text"_s)}};
                };
                const bool group = task.isFolder();
                const auto* file = task.files.first();
                const auto control = taskControl(task);
                Array actions;
                if (group)
                    actions.append(action(detailsAction()));
                actions.append(action(control));
                if (!group && task.state() == Transfer::Done)
                    actions.append(action(revealFileAction()));
                const auto status = group ? folderLabel(task) + u" · "_s + folderDetail(task)
                                          : label(*file) + u" · "_s + detail(*file);
                items.append(Object {{u"id"_s, task.id()}, {u"title"_s, task.name()}, {u"subtitle"_s, status},
                    {u"icon"_s, group ? u"ph:folder"_s : control.value(u"icon"_s).toString()}, {u"actions"_s, actions}});
            }
        }
        return {{u"items"_s, items}, {u"rerun"_s, interactive && text.isEmpty() && tick.isActive() ? 1 : 0}};
    }

    void request(const QJsonValue& id, const QString& method, const Object& p)
    {
        if (method == u"query")
            return rpc.respond(id, query(p));
        if (method == u"shutdown") {
            shutdown();
            return rpc.respond(id, Object {});
        }
        if (method != u"action")
            return rpc.respondError(id, -32601, u"Unknown method"_s);
        const auto item = p.value(u"item"_s).toObject().value(u"id"_s).toString();
        const auto action = p.value(u"action"_s).toString();
        QString why;
        if (item == u"add") {
            why = add(p.value(u"text"_s).toString(), folder());
        } else if (item == u"manage" || (p.value(u"trigger"_s) == u"status"_s && action == u"manage")) {
            show();
        } else if (p.value(u"trigger"_s) == u"status"_s && action == u"setup") {
            showSetup();
        } else if (p.value(u"trigger"_s) == u"status"_s && action == u"extension") {
            const auto path = QDir(QCoreApplication::applicationDirPath()).filePath(u"browser/manifest.json"_s);
            rpc.tool(u"show_in_folder"_s, {{u"path"_s, path}},
                [this](const QJsonValue&, const QString& error) { if (!error.isEmpty()) notice(error); });
        } else if (action == u"resume" || action == u"pause" || action == u"reveal" || action == u"open" || action == u"details" || action == u"default") {
            operateTask(item, action);
        }
        Array effects;
        if (!why.isEmpty())
            effects.append(Object {{u"type"_s, u"notify"_s}, {u"text"_s, why}});
        effects.append(Object {{u"type"_s, why.isEmpty() ? u"hide"_s : u"keep"_s}});
        rpc.respond(id, Object {{u"effects"_s, effects}});
    }

    void shutdown()
    {
        stopGitHub();
        if (tick.isActive()) {
            for (auto* job : std::as_const(jobs))
                if (job->state == Transfer::Running)
                    job->pause();
            save();
        }
        QCoreApplication::quit();
    }

    Protocol& rpc;
    Object settings, lastReport, lastDetails;
    bool zh = true, hostUi = false, visible = false, readable = true, storageOk = true;
    bool proxyOpen = false;
    Http* proxyTest = nullptr;
    std::optional<FolderFetch> folderFetch;
    QString proxyPath;
    Object proxyValues;
    QString queue, removing, detailsId;
    QList<Transfer*> jobs;
    QTimer tick;
    int ticks = 0;
    QString browserError;
    BrowserSetup setup;
    QTimer browserTimeout;
    bool setupOpen = false;
    bool historyOpen = false;
    Array lastHistory;
    Object look;
    ProgressPopup popup;
    DownloadTray tray;
    struct PopupState { qint64 dismiss = 0, confirm = 0; };
    QHash<QString, PopupState> popupRows;
    QHash<QString, FolderRate> folderRates;
    bool popupHidden = false;
    QElapsedTimer clock;
    QTimer popupTimer;
    BrowserBridge browser {[this](const QString& url, qint64 size, bool video) {
        return add(url, folder(), size, video);
    }};
};

} // namespace
} // namespace downloads

int main(int argc, char** argv)
{
    qInstallMessageHandler([](QtMsgType, const QMessageLogContext&, const QString& text) {
        std::fprintf(stderr, "%s\n", qUtf8Printable(text));
    });
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    QCoreApplication app(argc, argv);
    QByteArray pending;
    const auto first = downloads::Protocol::readFirst(&pending);
    if (!first || first->value(u"method"_s).toString() != u"initialize")
        return 2;
    downloads::Protocol protocol(pending);
    downloads::Manager manager(protocol, first->value(u"params"_s).toObject());
    protocol.respond(first->value(u"id"_s), Object {{u"protocolVersion"_s, u"1"_s}, {u"name"_s, u"csdjk.download"_s}});
    manager.update();
    return app.exec();
}
