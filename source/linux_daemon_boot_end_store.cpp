// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_daemon_boot_end_store.cpp -- the boot-end record's I/O
// (linux_boot_end_policy.h).  Included by linux_daemon_state.cpp, never built
// on its own: it uses that file's private directory, atomic-store and
// read helpers, so this record has exactly the protection of the guard and
// the fan ownership marker beside it -- root-owned 0600, temp + fsync +
// atomic rename + directory fsync, and a reader that refuses links, foreign
// owners, group/world access and any size but the record's own.  It decides
// whether a start-time write is paused, so it must not be forgeable by an
// unprivileged user or read back half-written.
//
// Also the shutdown verb (greencurve-boot-end.service's ExecStop) and the one
// question the start asks about the active-settings record.

bool linux_boot_end_record_store(const char* path, const LinuxBootEndRecord* record,
                                 char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (!linux_boot_end_record_valid(record)) {
        gc_strlcpy(err, errSize, "refusing invalid boot-end record");
        return false;
    }
    return store_record_atomic(path, record, sizeof(*record), "boot-end record",
                               err, errSize);
}

int linux_boot_end_record_load(const char* path, LinuxBootEndRecord* record,
                               char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    if (record) memset(record, 0, sizeof(*record));
    char name[256] = {};
    int dirfd = open_state_directory(path, name, sizeof(name), err, errSize);
    if (dirfd < 0) return -1;
    int fd = openat(dirfd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        int saved = errno;
        close(dirfd);
        // Absent is the first start, or the first after an upgrade.
        if (saved == ENOENT) return 0;
        gc_snprintf(err, errSize, "cannot open boot-end record: %s", strerror(saved));
        return -1;
    }
    LinuxBootEndRecord loaded = {};
    struct stat status = {};
    bool ok = fstat(fd, &status) == 0 && S_ISREG(status.st_mode) &&
        status.st_uid == 0 && status.st_nlink == 1 &&
        (status.st_mode & 0077) == 0 &&
        status.st_size == (off_t)sizeof(loaded) &&
        gc_read_record(::read, fd, &loaded, sizeof(loaded)) == (ssize_t)sizeof(loaded) &&
        linux_boot_end_record_valid(&loaded);
    close(fd);
    close(dirfd);
    if (!ok) {
        gc_strlcpy(err, errSize, "boot-end record is invalid");
        return -1;
    }
    if (record) *record = loaded;
    return 1;
}

bool linux_boot_end_record_remove(const char* path, char* err, size_t errSize) {
    if (err && errSize) err[0] = 0;
    char name[256] = {};
    int dirfd = open_state_directory(path, name, sizeof(name), err, errSize);
    if (dirfd < 0) return false;
    // unlinkat never follows a link, so only the entry itself can go.
    const bool present = unlinkat(dirfd, name, 0) == 0;
    const int removeError = present ? 0 : errno;
    const bool ok = present ? fsync(dirfd) == 0 : removeError == ENOENT;
    if (!ok) gc_snprintf(err, errSize, "cannot remove boot-end record: %s",
                         strerror(present ? errno : removeError));
    close(dirfd);
    return ok;
}

bool linux_boot_end_active_settings_recorded(const char* activePath) {
    // Presence only: the start must not run the active record's loader twice,
    // and that loader removes records it cannot use.  Anything but "no such
    // file" counts as recorded, so a doubt arms instead of staying silent.
    struct stat status = {};
    if (!activePath || !activePath[0]) return true;
    if (lstat(activePath, &status) == 0) return true;
    return errno != ENOENT;
}

LinuxBootEndShutdownOutcome linux_boot_end_mark_shutdown(const char* statePath,
                                                         const char* recordPath,
                                                         const char* currentBootId,
                                                         char* message, size_t messageSize) {
    char local[256] = {};
    char* detail = message && messageSize ? message : local;
    const size_t detailSize = message && messageSize ? messageSize : sizeof(local);
    detail[0] = 0;
    // The daemon holds this lock for its whole life.  Free means no daemon is
    // running and none can start while the record is judged; busy means this
    // is not the end of the boot.
    char lockError[192] = {};
    const int lockFd = linux_daemon_lock_instance(statePath, lockError, sizeof(lockError));
    if (lockFd < 0) {
        const bool busy = errno == EWOULDBLOCK;
        gc_snprintf(detail, detailSize, busy
            ? "a daemon still holds its instance lock, so the boot is not ending; "
              "the record keeps saying settings are applied"
            : "cannot take the daemon instance lock: %s", lockError);
        return busy ? LINUX_BOOT_END_SHUTDOWN_DAEMON_RUNNING : LINUX_BOOT_END_SHUTDOWN_FAILED;
    }
    LinuxBootEndRecord record = {}, shutdown = {};
    char loadError[192] = {};
    const int loaded = linux_boot_end_record_load(recordPath, &record, loadError, sizeof(loadError));
    const LinuxBootEndLoad load = loaded > 0 ? LINUX_BOOT_END_LOAD_VALID
        : loaded == 0 ? LINUX_BOOT_END_LOAD_ABSENT : LINUX_BOOT_END_LOAD_UNREADABLE;
    LinuxBootEndShutdownOutcome outcome = linux_boot_end_plan_shutdown(
        load, &record, currentBootId, &shutdown);
    if (outcome == LINUX_BOOT_END_SHUTDOWN_RECORDED) {
        char storeError[192] = {};
        if (linux_boot_end_record_store(recordPath, &shutdown, storeError, sizeof(storeError))) {
            gc_strlcpy(detail, detailSize, "orderly shutdown recorded; the next boot replays "
                       "the settings as usual");
        } else {
            outcome = LINUX_BOOT_END_SHUTDOWN_FAILED;
            gc_snprintf(detail, detailSize, "the orderly shutdown could not be recorded (%s); "
                        "the next boot pauses automatic restore", storeError);
        }
    } else if (outcome == LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED) {
        gc_snprintf(detail, detailSize, "nothing of Green Curve's is applied in this boot "
                    "(record %s)", load == LINUX_BOOT_END_LOAD_ABSENT ? "absent"
                    : linux_boot_end_state_name(record.state));
    } else if (outcome == LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT) {
        gc_snprintf(detail, detailSize, "the record names another boot (%s); it stays for "
                    "the next start", record.bootId[0] ? record.bootId : "<unknown>");
    } else {
        gc_snprintf(detail, detailSize, "the record cannot be read (%s); the next start pauses "
                    "on it", loadError[0] ? loadError : "invalid");
    }
    close(lockFd);
    return outcome;
}
