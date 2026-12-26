// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
#pragma once

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// Staged siblings and backups stay on the destination filesystem. Every
// live replacement and restoration is one rename.
class LinuxInstallFile {
public:
    // Installed files belong to root:root. The owner is a parameter only so the
    // unprivileged regression fixture can stage files it is allowed to chown.
    explicit LinuxInstallFile(const char* path, uid_t owner = 0, gid_t group = 0)
        : path_(path), owner_(owner), group_(group) {}
    LinuxInstallFile(const LinuxInstallFile&) = delete;
    LinuxInstallFile& operator=(const LinuxInstallFile&) = delete;
    ~LinuxInstallFile() {
        if (!staged_.empty()) unlink(staged_.c_str());
        // A failed restoration leaves its backup available for recovery.
        if (!installed_) discard_backup();
    }

    int stage(mode_t mode) {
        std::string name = path_ + ".stage.XXXXXX";
        int fd = mkostemp(name.data(), O_CLOEXEC);
        if (fd < 0) return -1;
        staged_ = name;
        // The group is explicit as well: a staged file otherwise inherits the
        // process's egid (sudo -g) or a setgid parent directory's group.
        if (fchown(fd, owner_, group_) == 0 && fchmod(fd, mode) == 0) return fd;
        const int error = errno;
        close(fd);
        errno = error;
        return -1;
    }

    bool save_previous() {
        struct stat file = {};
        if (lstat(path_.c_str(), &file) != 0) return errno == ENOENT;
        if (!S_ISREG(file.st_mode) || file.st_uid != geteuid() || (file.st_mode & 0022)) {
            errno = EPERM;
            return false;
        }
        std::string backup = staged_ + ".previous";
        if (link(path_.c_str(), backup.c_str()) != 0) return false;
        backup_ = backup;
        return sync_parent();
    }

    bool publish() {
        if (rename(staged_.c_str(), path_.c_str()) != 0) return false;
        staged_.clear();
        installed_ = true;
        return sync_parent();
    }

    bool restore() {
        if (!installed_) return true;
        const bool restored = backup_.empty()
            ? unlink(path_.c_str()) == 0
            : rename(backup_.c_str(), path_.c_str()) == 0;
        if (!restored) return false;
        backup_.clear();
        installed_ = false;
        return sync_parent();
    }

    bool commit() { return discard_backup(); }
    const char* path() const { return path_.c_str(); }
    const char* backup() const { return backup_.c_str(); }
    // After save_previous(): this path held a file before the installation.
    bool had_previous() const { return !backup_.empty(); }

private:
    bool sync_parent() const {
        const std::string directory = path_.substr(0, path_.find_last_of('/'));
        int fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0) return false;
        const int synced = fsync(fd);
        const int error = errno;
        close(fd);
        errno = error;
        return synced == 0;
    }

    bool discard_backup() {
        if (backup_.empty()) return true;
        if (unlink(backup_.c_str()) != 0) return false;
        backup_.clear();
        return sync_parent();
    }

    std::string path_;
    std::string staged_;
    std::string backup_;
    uid_t owner_;
    gid_t group_;
    bool installed_ = false;
};

// One lock covers a whole installation or removal, greencurve-setup.sh's own
// steps included. It is a file of its own, never deleted: a lock on the install
// directory would end with the directory the uninstall removes, and anyone who
// can read a directory can also lock it.
#define GC_SETUP_LOCK_PATH "/run/greencurve-setup.lock"
// Names the descriptor on which greencurve-setup.sh already holds the lock.
#define GC_SETUP_LOCK_FD_ENV "GREENCURVE_SETUP_LOCK_FD"
// Exit status when the lock could not be taken: nothing was changed, and the
// caller must not clean up either (EX_TEMPFAIL; the script tests for it).
#define GC_SETUP_LOCK_UNAVAILABLE_EXIT 75

// The descriptor a setup script passed down, -1 without one, -2 when the value
// names none.
static inline int linux_setup_lock_inherited_fd(const char* value) {
    if (!value || !value[0]) return -1;
    char* end = nullptr;
    errno = 0;
    const long fd = strtol(value, &end, 10);
    return errno == 0 && end && !*end && fd > STDERR_FILENO && fd <= 0xFFFF ? (int)fd : -2;
}

class LinuxServiceInstallLock {
public:
    // With an inherited descriptor the lock belongs to the caller's open file:
    // taking it again succeeds, and closing our copy does not release it. The
    // owner is a parameter only for the unprivileged regression fixture.
    explicit LinuxServiceInstallLock(const char* path, int inherited = -1, uid_t owner = 0)
        : fd_(inherited != -1 ? inherited
                              : open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)) {
        if (fd_ < 0) {
            if (inherited != -1) errno = EBADF;
            fd_ = -1;
            return;
        }
        if (acquire(path, owner)) return;
        const int error = errno;
        close(fd_);
        fd_ = -1;
        errno = error;
    }
    LinuxServiceInstallLock(const LinuxServiceInstallLock&) = delete;
    LinuxServiceInstallLock& operator=(const LinuxServiceInstallLock&) = delete;
    ~LinuxServiceInstallLock() { if (fd_ >= 0) close(fd_); }
    bool locked() const { return fd_ >= 0; }

private:
    bool acquire(const char* path, uid_t owner) {
        // Commands this process starts must not carry the lock past its end.
        const int flags = fcntl(fd_, F_GETFD);
        if (flags < 0 || fcntl(fd_, F_SETFD, flags | FD_CLOEXEC) != 0) return false;
        struct stat held = {}, named = {};
        if (fstat(fd_, &held) != 0 || lstat(path, &named) != 0) return false;
        if (!S_ISREG(held.st_mode) || held.st_uid != owner ||
            held.st_dev != named.st_dev || held.st_ino != named.st_ino) {
            errno = EPERM;
            return false;
        }
        return fchmod(fd_, 0600) == 0 && flock(fd_, LOCK_EX | LOCK_NB) == 0;
    }

    int fd_;
};
