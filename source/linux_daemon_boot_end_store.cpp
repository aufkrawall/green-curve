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
