#pragma once

#include "Transfer.h"

namespace downloads {

// A snapshot for the UI. The scheduler and partial files remain per transfer.
struct DownloadTask {
    QList<Transfer*> files;
    int running = 0, waiting = 0, paused = 0, failed = 0, done = 0;
    qint64 received = 0, speed = 0;
    double fractions = 0;

    void append(Transfer* file);
    const QString& id() const { return files.first()->taskId(); }
    bool isFolder() const { return !files.first()->groupId.isEmpty(); }
    QString name() const;
    Transfer::State state() const;
    double progress() const;
};

QList<DownloadTask> downloadTasks(const QList<Transfer*>& jobs);

} // namespace downloads
