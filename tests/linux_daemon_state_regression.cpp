// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Exercise the production file loader/store without requiring a root test job.
#include "linux_daemon_state.h"
#include "desired_settings_ui_policy.h"
#include "platform.h"
#include "linux_service_install_files.h"
#include "posix_test_environment.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static char fixtureRoot[4096];
static int fixture_fstat(int fd, struct stat* status) {
    const int result = ::fstat(fd, status);
    if (result != 0 || status->st_uid != geteuid()) return result;
    char descriptor[64]{}, path[4096]{};
    snprintf(descriptor, sizeof(descriptor), "/proc/self/fd/%d", fd);
    const ssize_t count = readlink(descriptor, path, sizeof(path) - 1);
    if (count < 0) return result;
    path[count] = 0;
    const size_t rootSize = strlen(fixtureRoot);
    if (rootSize && !strncmp(path, fixtureRoot, rootSize) &&
        (!path[rootSize] || path[rootSize] == '/')) {
        // Only this fixture's owned scratch tree gets synthetic root identity.
        // Modes, inode types, links, reads, fsync and replacement stay real.
        status->st_uid = 0;
    }
    return result;
}
static int fixture_fchown(int fd, uid_t owner, gid_t group) {
    if (geteuid() != 0 && owner == 0 && group == 0) {
        struct stat actual{}, adapted{};
        if (::fstat(fd, &actual) == 0 && actual.st_uid == geteuid() &&
            fixture_fstat(fd, &adapted) == 0 && adapted.st_uid == 0)
            return ::fchown(fd, geteuid(), getegid());
    }
    return ::fchown(fd, owner, group);
}
#define fstat fixture_fstat
#define fchown fixture_fchown
#include "linux_daemon_state.cpp"
#undef fstat
#undef fchown

struct Scratch {
    char path[4096]{};
    Scratch() {
        if (gc_test_make_temp_dir(fixtureRoot, sizeof(fixtureRoot), "greencurve-state", 128))
            snprintf(path, sizeof(path), "%s/active.bin", fixtureRoot);
    }
    ~Scratch() {
        if (*path) unlink(path);
        if (*fixtureRoot) rmdir(fixtureRoot);
    }
};
template<class T> static bool write_fixture(const char* path, const T& value) {
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    const bool ok = write_all(fd, &value, sizeof(value));
    return close(fd) == 0 && ok;
}
template<class T> static bool read_fixture(const char* path, T& value) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    const ssize_t count = gc_read_record(::read, fd, &value, sizeof(value));
    char extra = 0;
    const bool ok = count == (ssize_t)sizeof(value) && read(fd, &extra, 1) == 0;
    return close(fd) == 0 && ok;
}
static bool stage_installer_fixture(LinuxInstallFile& file, char contents) {
    const int fd = file.stage(0600);
    if (fd < 0) return false;
    const bool wrote = write_all(fd, &contents, sizeof(contents)) && fsync(fd) == 0;
    return close(fd) == 0 && wrote;
}

// The setup lock, as the binary alone and as a child of greencurve-setup.sh.
static int run_setup_lock_fixture() {
    const std::string lockPath = std::string(fixtureRoot) + "/setup.lock";
    const std::string otherPath = std::string(fixtureRoot) + "/other.lock";
    const auto available = [&] {
        return LinuxServiceInstallLock(lockPath.c_str(), -1, geteuid()).locked();
    };
    int outcome = 0;
    {
        LinuxServiceInstallLock first(lockPath.c_str(), -1, geteuid());
        LinuxServiceInstallLock second(lockPath.c_str(), -1, geteuid());
        struct stat info = {};
        if (!first.locked() || second.locked() || errno != EWOULDBLOCK ||
            stat(lockPath.c_str(), &info) != 0 || (info.st_mode & 0777) != 0600) outcome = 12;
    }
    if (!outcome && !available()) outcome = 40;
    // The script's descriptor: the binary's copy takes the same lock and leaves
    // it held when it is done, so the script's own cleanup is still covered.
    const int script = open(lockPath.c_str(), O_RDWR | O_CLOEXEC);
    if (!outcome && (script < 0 || flock(script, LOCK_EX | LOCK_NB) != 0)) outcome = 41;
    if (!outcome) {
        LinuxServiceInstallLock child(lockPath.c_str(), dup(script), geteuid());
        if (!child.locked() || available()) outcome = 42;
    }
    if (!outcome && available()) outcome = 43;
    // Another file's descriptor proves nothing about this lock.
    if (!outcome) {
        const int other = open(otherPath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (other < 0 || LinuxServiceInstallLock(lockPath.c_str(), other, geteuid()).locked() ||
            errno != EPERM) outcome = 44;
    }
    if (script >= 0) close(script);
    if (!outcome && !available()) outcome = 45;
    // A value that names no usable descriptor refuses; it is not "no script".
    if (!outcome && (linux_setup_lock_inherited_fd(nullptr) != -1 ||
                     linux_setup_lock_inherited_fd("") != -1 ||
                     linux_setup_lock_inherited_fd("9") != 9 ||
                     linux_setup_lock_inherited_fd("2") != -2 ||
                     linux_setup_lock_inherited_fd("9x") != -2 ||
                     linux_setup_lock_inherited_fd("-1") != -2 ||
                     LinuxServiceInstallLock(lockPath.c_str(), -2, geteuid()).locked())) outcome = 46;
    unlink(lockPath.c_str());
    unlink(otherPath.c_str());
    return outcome;
}

static int run_install_files_fixture(const char* path) {
    if (const int failure = run_setup_lock_fixture()) return failure;
    const std::string newPath = std::string(path) + ".resume";
    if (!write_fixture(path, 'o')) return 13;
    LinuxInstallFile existing(path, geteuid(), getegid());
    LinuxInstallFile fresh(newPath.c_str(), geteuid(), getegid());
    if (!stage_installer_fixture(existing, 'u') || !stage_installer_fixture(fresh, 'n') ||
        !existing.save_previous() || !fresh.save_previous() ||
        !existing.had_previous() || fresh.had_previous()) return 14;
    char observed = 0;
    if (!read_fixture(path, observed) || observed != 'o' || access(newPath.c_str(), F_OK) == 0)
        return 15;
    const std::string oldBackup = existing.backup();
    if (!existing.publish() || !fresh.publish() ||
        !read_fixture(path, observed) || observed != 'u' ||
        !read_fixture(newPath.c_str(), observed) || observed != 'n') {
        fresh.restore();
        existing.restore();
        return 16;
    }
    // Activation rejected the replacement: recover the installed file and
    // remove the unit that only the failed upgrade introduced.
    if (!fresh.restore() || !existing.restore() || !read_fixture(path, observed) ||
        observed != 'o' || access(newPath.c_str(), F_OK) == 0 || access(oldBackup.c_str(), F_OK) == 0)
        return 17;

    LinuxInstallFile committed(path, geteuid(), getegid());
    if (!stage_installer_fixture(committed, 'c') || !committed.save_previous()) return 18;
    const std::string committedBackup = committed.backup();
    if (!committed.publish() || !committed.commit() ||
        !read_fixture(path, observed) || observed != 'c' || access(committedBackup.c_str(), F_OK) == 0)
        return 19;

    // A publish failure after another file was replaced can restore the
    // earlier file. A directory occupying the second fresh target refuses rename.
    LinuxInstallFile firstFile(path, geteuid(), getegid());
    LinuxInstallFile blocked(newPath.c_str(), geteuid(), getegid());
    if (!stage_installer_fixture(firstFile, 'x') || !stage_installer_fixture(blocked, 'y') ||
        !firstFile.save_previous() || !blocked.save_previous() || mkdir(newPath.c_str(), 0700))
        return 20;
    const bool rejected = firstFile.publish() && !blocked.publish();
    const bool restored = firstFile.restore();
    if (rmdir(newPath.c_str()) || !rejected || !restored ||
        !read_fixture(path, observed) || observed != 'c') return 21;
    // Staged files carry the explicit owner, group and mode, never the process's
    // umask or a setgid parent's group. Production passes root:root; the
    // unprivileged fixture can only chown to a group it belongs to.
    gid_t groups[64] = {};
    const int groupCount = getgroups((int)(sizeof(groups) / sizeof(groups[0])), groups);
    gid_t otherGroup = getegid();
    for (int i = 0; i < groupCount; ++i)
        if (groups[i] != getegid()) { otherGroup = groups[i]; break; }
    LinuxInstallFile owned(path, geteuid(), otherGroup);
    const int ownedFd = owned.stage(0640);
    struct stat ownedStat = {};
    const bool ownedOk = ownedFd >= 0 && fstat(ownedFd, &ownedStat) == 0 &&
        ownedStat.st_uid == geteuid() && ownedStat.st_gid == otherGroup &&
        (ownedStat.st_mode & 07777) == 0640;
    if (ownedFd >= 0) close(ownedFd);
    if (!ownedOk) return 22;
    // Root-only ownership is the production default.
    LinuxInstallFile rootDefault(path);
    const int rootFd = rootDefault.stage(0644);
    if (geteuid() == 0) {
        struct stat rootStat = {};
        const bool rootOk = rootFd >= 0 && fstat(rootFd, &rootStat) == 0 &&
            rootStat.st_uid == 0 && rootStat.st_gid == 0;
        if (rootFd >= 0) close(rootFd);
        if (!rootOk) return 23;
    } else if (rootFd >= 0) {
        // An unprivileged process cannot hand a file to root, so staging must
        // refuse instead of silently leaving it owned by the caller.
        close(rootFd);
        return 24;
    }
    puts("Linux installer files: staging, lock, activation rollback, partial publish and commit passed");
    return 0;
}

static bool daemon_instance_lock_fixture(const char* statePath) {
    char why[192]{};
    const int first = linux_daemon_lock_instance(statePath, why, sizeof(why));
    if (first < 0) return false;
    const int duplicate = linux_daemon_lock_instance(statePath, why, sizeof(why));
    // errno names the refusal: the shutdown verb reads EWOULDBLOCK as "a
    // daemon is running" (linux_boot_end_mark_shutdown).
    const bool duplicateRefused = duplicate < 0 && errno == EWOULDBLOCK &&
        strstr(why, "instance lock");
    if (duplicate >= 0) close(duplicate);
    close(first);
    const int replacement = linux_daemon_lock_instance(statePath, why, sizeof(why));
    if (replacement < 0) return false;
    close(replacement);
    return duplicateRefused;
}

// The boot-end record (linux_boot_end_policy.h) through the same private
// store: absent, round trip at 0600, refusal of an invalid record, and
// rejection of a group-readable or damaged file.
static int run_boot_end_record_fixture() {
    char path[4200]{};
    snprintf(path, sizeof(path), "%s/boot-end.bin", fixtureRoot);
    char why[256]{};
    LinuxBootEndRecord loaded{}, record{};
    if (linux_boot_end_record_load(path, &loaded, why, sizeof(why)) != 0) return 26;
    linux_boot_end_record_initialize(&record, "fixture-boot", LINUX_BOOT_END_APPLIED);
    int failure = 0;
    struct stat st{};
    LinuxBootEndRecord invalid = record;
    invalid.state = LINUX_BOOT_END_NONE;
    invalid.checksum = linux_boot_end_record_checksum(&invalid);
    if (!linux_boot_end_record_store(path, &record, why, sizeof(why)) ||
        linux_boot_end_record_load(path, &loaded, why, sizeof(why)) != 1 ||
        memcmp(&loaded, &record, sizeof(record))) failure = 27;
    else if (stat(path, &st) != 0 || (st.st_mode & 0777) != 0600) failure = 28;
    else if (linux_boot_end_record_store(path, &invalid, why, sizeof(why))) failure = 29;
    else if (chmod(path, 0644) != 0 ||
             linux_boot_end_record_load(path, &loaded, why, sizeof(why)) != -1) failure = 30;
    else {
        record.checksum ^= 1;
        if (chmod(path, 0600) != 0 || !write_fixture(path, record) ||
            linux_boot_end_record_load(path, &loaded, why, sizeof(why)) != -1) failure = 31;
        // An install rollback removes the record, readable or not; one that is
        // already gone is fine, a directory in its place is not.
        else if (!linux_boot_end_record_remove(path, why, sizeof(why)) || access(path, F_OK) == 0 ||
                 !linux_boot_end_record_remove(path, why, sizeof(why)) || why[0] ||
                 mkdir(path, 0700) != 0 ||
                 linux_boot_end_record_remove(path, why, sizeof(why)) || !why[0]) failure = 38;
        rmdir(path);
    }
    unlink(path);
    return failure;
}

// greencurve-boot-end.service's verb over the real lock and store
// (linux_boot_end_mark_shutdown): nothing to do without a record; nothing
// recorded while a daemon holds the instance lock; this boot's APPLIED becomes
// SHUTDOWN at 0600 once the lock is free; another boot's evidence and an
// unreadable record stay; and the active-settings presence check.
static int run_boot_end_shutdown_fixture(const char* statePath) {
    char record[4200]{}, message[384]{}, why[256]{};
    snprintf(record, sizeof(record), "%s/boot-end.bin", fixtureRoot);
    unlink(record);
    if (linux_boot_end_mark_shutdown(statePath, record, "boot-x", message, sizeof(message)) !=
            LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED || access(record, F_OK) == 0) return 32;
    LinuxBootEndRecord applied{}, loaded{};
    linux_boot_end_record_initialize(&applied, "boot-x", LINUX_BOOT_END_APPLIED);
    if (!linux_boot_end_record_store(record, &applied, why, sizeof(why))) return 33;
    int failure = 0;
    const int daemon = linux_daemon_lock_instance(statePath, why, sizeof(why));
    if (daemon < 0) failure = 33;
    else {
        if (linux_boot_end_mark_shutdown(statePath, record, "boot-x", message, sizeof(message)) !=
                LINUX_BOOT_END_SHUTDOWN_DAEMON_RUNNING || !strstr(message, "instance lock") ||
            linux_boot_end_record_load(record, &loaded, why, sizeof(why)) != 1 ||
            loaded.state != LINUX_BOOT_END_APPLIED) failure = 33;
        close(daemon);
    }
    struct stat st{};
    if (!failure &&
        (linux_boot_end_mark_shutdown(statePath, record, "boot-x", message, sizeof(message)) !=
             LINUX_BOOT_END_SHUTDOWN_RECORDED ||
         linux_boot_end_record_load(record, &loaded, why, sizeof(why)) != 1 ||
         loaded.state != LINUX_BOOT_END_SHUTDOWN || strcmp(loaded.bootId, "boot-x") ||
         stat(record, &st) != 0 || (st.st_mode & 0777) != 0600)) failure = 34;
    // The lock is not left held: a daemon can start right after.
    if (!failure) {
        const int next = linux_daemon_lock_instance(statePath, why, sizeof(why));
        if (next < 0) failure = 34;
        else close(next);
    }
    if (!failure &&
        (linux_boot_end_mark_shutdown(statePath, record, "boot-x", message, sizeof(message)) !=
             LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED ||
         linux_boot_end_mark_shutdown(statePath, record, "boot-y", message, sizeof(message)) !=
             LINUX_BOOT_END_SHUTDOWN_NOTHING_APPLIED)) failure = 35;
    if (!failure &&
        (!linux_boot_end_record_store(record, &applied, why, sizeof(why)) ||
         linux_boot_end_mark_shutdown(statePath, record, "boot-y", message, sizeof(message)) !=
             LINUX_BOOT_END_SHUTDOWN_OTHER_BOOT ||
         linux_boot_end_record_load(record, &loaded, why, sizeof(why)) != 1 ||
         memcmp(&loaded, &applied, sizeof(loaded)))) failure = 35;
    if (!failure &&
        (chmod(record, 0644) != 0 ||
         linux_boot_end_mark_shutdown(statePath, record, "boot-x", message, sizeof(message)) !=
             LINUX_BOOT_END_SHUTDOWN_UNREADABLE ||
         chmod(record, 0600) != 0 ||
         linux_boot_end_record_load(record, &loaded, why, sizeof(why)) != 1 ||
         loaded.state != LINUX_BOOT_END_APPLIED)) failure = 36;
    unlink(record);
    if (!failure) {
        char missing[4200]{}, notDir[4200]{};
        snprintf(missing, sizeof(missing), "%s/no-active.bin", fixtureRoot);
        snprintf(notDir, sizeof(notDir), "%s/not-a-dir/active.bin", record);
        const int fd = open(record, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd >= 0) close(fd);
        // Present, absent, and undecidable (counts as present: a doubt arms).
        if (fd < 0 || !linux_boot_end_active_settings_recorded(record) ||
            linux_boot_end_active_settings_recorded(missing) ||
            !linux_boot_end_active_settings_recorded(notDir) ||
            !linux_boot_end_active_settings_recorded(nullptr)) failure = 37;
        unlink(record);
    }
    return failure;
}

int main() {
    Scratch scratch;
    if (!*scratch.path) return 1;
    if (!daemon_instance_lock_fixture(scratch.path)) return 25;
    GpuAdapterInfo gpu{}; gpu.valid = gpu.pciInfoValid = 1;
    gpu.pciDomain = 2; gpu.pciBus = 3;
    DesiredSettings desired{}; desired.hasGpuOffset = 1; desired.gpuOffsetMHz = -17;
    desired.authoring.graphicsPrecise = 1; desired.authoring.graphicsSurface = DESIRED_GRAPHICS_GLOBAL;
    desired.authoring.graphicsOffsetHz = -17000000;
    LinuxDaemonStateRecordSchema7 old{};
    old.magic = LINUX_DAEMON_RECORD_MAGIC; old.version = LINUX_DAEMON_RECORD_PRE_GRAPHICS_RECOVERY_VERSION;
    old.size = sizeof(old); old.state = LINUX_DAEMON_RECORD_ACTIVE;
    old.targetGpu = gpu; old.targetLocationRole = GPU_LOCATION_ROLE_REQUIRED;
    desired_settings_narrow_schema5(&old.desired, &desired);
    old.checksum = linux_daemon_record_hash_bytes(&old, offsetof(LinuxDaemonStateRecordSchema7, checksum));
    memset((unsigned char*)&old + offsetof(LinuxDaemonStateRecordSchema7, checksum) + sizeof(old.checksum),
        0xff, sizeof(old) - offsetof(LinuxDaemonStateRecordSchema7, checksum) - sizeof(old.checksum));
    if (!write_fixture(scratch.path, old)) return 2;
    LinuxDaemonStateRecord loaded{}; char why[512]{}; bool migrated = false;
    if (linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_LOADED ||
        !migrated || loaded.graphicsControlSurfaces || loaded.version != LINUX_DAEMON_RECORD_VERSION ||
        !desired_settings_equal(&desired, &loaded.desired)) return 3;
    LinuxDaemonStateRecordSchema7 reread{};
    if (!read_fixture(scratch.path, reread) || memcmp(&reread, &old, sizeof(old))) return 4;
    LinuxDaemonStateRecord prepared{};
    linux_daemon_record_initialize(&prepared, LINUX_DAEMON_RECORD_PREPARED, &gpu, &desired,
        51, SERVICE_OPERATION_IN_PROGRESS, GPU_LOCATION_ROLE_REQUIRED, nullptr, GRAPHICS_SCALAR_RECOVERY_ALL);
    if (!linux_daemon_state_store(scratch.path, &prepared, why, sizeof(why))) {
        fprintf(stderr, "daemon state fixture: prepared store refused: %s\n", why);
        return 5;
    }
    if (linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_LOADED ||
        migrated || memcmp(&loaded, &prepared, sizeof(loaded))) return 6;
    const auto uncertain = linux_daemon_record_as_uncertain(&loaded);
    if (uncertain.graphicsControlSurfaces != GRAPHICS_SCALAR_RECOVERY_ALL ||
        !linux_daemon_state_store(scratch.path, &uncertain, why, sizeof(why))) return 7;
    prepared.memoryControlSurfaces = 4; prepared.checksum = linux_daemon_record_checksum(&prepared);
    if (linux_daemon_state_store(scratch.path, &prepared, why, sizeof(why)) ||
        !read_fixture(scratch.path, loaded) || memcmp(&loaded, &uncertain, sizeof(loaded))) return 8;
    // Valid v11 record (same 4816 B layout, memoryControlSurfaces == 0) upgrades to v12 on load;
    // corrupted v11 with nonzero reserved slot is rejected.
    LinuxDaemonStateRecord v11 = uncertain;
    v11.version = LINUX_DAEMON_RECORD_PRE_MEMORY_SURFACE_VERSION;
    v11.memoryControlSurfaces = 0; v11.checksum = linux_daemon_record_checksum(&v11);
    if (!write_fixture(scratch.path, v11) ||
        linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_LOADED ||
        !migrated || loaded.version != LINUX_DAEMON_RECORD_VERSION || loaded.memoryControlSurfaces != 0) return 8;
    v11.memoryControlSurfaces = 1; v11.checksum = linux_daemon_record_checksum(&v11);
    if (!write_fixture(scratch.path, v11) ||
        linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_INVALID_REMOVED)
        return 8;
    if (!linux_daemon_state_store(scratch.path, &uncertain, why, sizeof(why))) return 8;
    loaded.checksum ^= 1;
    if (!write_fixture(scratch.path, loaded) ||
        linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_INVALID_REMOVED ||
        access(scratch.path, F_OK) == 0) return 9;
    if (!write_fixture(scratch.path, old) || chmod(scratch.path, 0644)) return 10;
    if (linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_INVALID_REMOVED ||
        access(scratch.path, F_OK) == 0) return 11;
    if (const int bootEnd = run_boot_end_record_fixture()) return bootEnd;
    if (const int shutdown = run_boot_end_shutdown_fixture(scratch.path)) return shutdown;

    // 39: linux_daemon_operation_load() accepts an exact-size record and
    // rejects a record with trailing bytes appended.
    {
        char opPath[4200] = {};
        snprintf(opPath, sizeof(opPath), "%s.op", scratch.path);
        LinuxDaemonOperationRecord op = {};
        linux_daemon_operation_initialize(&op, 99, SERVICE_OPERATION_SUCCEEDED,
                                          SERVICE_STATUS_OK, SERVICE_OUTCOME_SEVERITY_SUCCESS,
                                          "ok");
        LinuxDaemonOperationRecord loadedOp = {};
        if (!linux_daemon_operation_store(opPath, &op, why, sizeof(why)) ||
            !linux_daemon_operation_load(opPath, &loadedOp, why, sizeof(why)) ||
            loadedOp.operationId != 99) {
            unlink(opPath);
            return 39;
        }
        int appendFd = open(opPath, O_WRONLY | O_APPEND | O_CLOEXEC);
        const unsigned char extraByte = 0x5A;
        bool appended = appendFd >= 0 && write(appendFd, &extraByte, 1) == 1;
        if (appendFd >= 0) close(appendFd);
        const bool rejectedTrailing = appended &&
            !linux_daemon_operation_load(opPath, &loadedOp, why, sizeof(why));
        unlink(opPath);
        if (!rejectedTrailing) return 39;
    }

    // 50-54: a journal written by a daemon that runs several GPUs (k records
    // back to back) is kept: reported as several records, never deleted as an
    // unknown layout, and neither replaced nor removed by this daemon.
    struct TwoRecords { LinuxDaemonStateRecord first, second; } pair{};
    pair.first = uncertain;
    GpuAdapterInfo second = gpu; second.pciBus = 4;
    linux_daemon_record_initialize(&pair.second, LINUX_DAEMON_RECORD_ACTIVE, &second, &desired,
        0, SERVICE_OPERATION_NONE, GPU_LOCATION_ROLE_REQUIRED, nullptr, 0);
    if (!write_fixture(scratch.path, pair)) return 50;
    if (linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_MULTIPLE ||
        !strstr(why, "2 GPU records")) return 51;
    if (linux_daemon_state_store(scratch.path, &prepared, why, sizeof(why)) ||
        linux_daemon_state_store(scratch.path, &uncertain, why, sizeof(why)) ||
        linux_daemon_state_remove(scratch.path, why, sizeof(why))) return 52;
    TwoRecords kept{};
    if (!read_fixture(scratch.path, kept) || memcmp(&kept, &pair, sizeof(pair))) return 53;
    if (unlink(scratch.path) != 0) return 54;
    // 55: a multi-GPU journal with > MAX_GPU_ADAPTERS (9) records is still
    // recognized and preserved rather than classified invalid and deleted.
    LinuxDaemonStateRecord nine[9]{};
    for (unsigned int i = 0; i < 9; ++i) {
        GpuAdapterInfo g = gpu;
        g.pciBus = 1 + i;
        linux_daemon_record_initialize(&nine[i], LINUX_DAEMON_RECORD_ACTIVE, &g, &desired,
            0, SERVICE_OPERATION_NONE, GPU_LOCATION_ROLE_REQUIRED, nullptr, 0);
    }
    if (linux_daemon_state_set_entry_count((long long)sizeof(nine)) != 9 ||
        !write_fixture(scratch.path, nine)) return 55;
    if (linux_daemon_state_load(scratch.path, &loaded, why, sizeof(why), &migrated) != LINUX_DAEMON_STATE_MULTIPLE ||
        !strstr(why, "9 GPU records") ||
        linux_daemon_state_store(scratch.path, &prepared, why, sizeof(why)) ||
        linux_daemon_state_remove(scratch.path, why, sizeof(why)) ||
        access(scratch.path, F_OK) != 0) return 55;
    if (unlink(scratch.path) != 0) return 55;
    puts("Linux daemon state files: instance lock, frozen migration, durable coverage, "
         "boot-end record, shutdown verb, invalid-record rejection and multi-GPU journal preservation passed");
    return run_install_files_fixture(scratch.path);
}
