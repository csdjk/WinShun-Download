#include "DownloadTask.h"

#include <QDir>
#include <QHash>

#include <algorithm>

namespace downloads {

void DownloadTask::append(Transfer* file)
{
    files.append(file);
    switch (file->state) {
    case Transfer::Running: ++running; speed += file->speed; break;
    case Transfer::Queued: ++waiting; break;
    case Transfer::Paused: ++paused; break;
    case Transfer::Failed: ++failed; break;
    case Transfer::Done: ++done; break;
    }
    received += file->received;
    // Some GitHub listings have no sizes. Give each file equal weight
    // throughout the download so discovering a size cannot move the bar back.
    if (file->state == Transfer::Done)
        fractions += 1;
    else if (file->total > 0)
        fractions += std::clamp(double(file->received) / file->total, 0., 1.);
}

QString DownloadTask::name() const
{
    return isFolder() ? QDir(files.first()->groupRoot).dirName() : files.first()->name;
}

Transfer::State DownloadTask::state() const
{
    if (running) return Transfer::Running;
    if (waiting) return Transfer::Queued;
    if (paused) return Transfer::Paused;
    if (failed) return Transfer::Failed;
    return Transfer::Done;
}

double DownloadTask::progress() const
{
    if (state() == Transfer::Done)
        return 1;
    if (!isFolder() && files.first()->total <= 0)
        return -1;
    return std::min(0.999, fractions / files.size());
}

QList<DownloadTask> downloadTasks(const QList<Transfer*>& jobs)
{
    QList<DownloadTask> tasks;
    QHash<QString, qsizetype> folders;
    for (auto* job : jobs) {
        if (!job->groupId.isEmpty()) {
            auto it = folders.constFind(job->groupId);
            if (it != folders.cend()) {
                tasks[*it].append(job);
                continue;
            }
            folders.insert(job->groupId, tasks.size());
        }
        tasks.emplaceBack().append(job);
    }
    // Leave work in queue order, with the most recent completions below it.
    auto completed = std::stable_partition(tasks.begin(), tasks.end(), [](const DownloadTask& task) {
        return task.state() != Transfer::Done;
    });
    std::reverse(completed, tasks.end());
    return tasks;
}

} // namespace downloads
