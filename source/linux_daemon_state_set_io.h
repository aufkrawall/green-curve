// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
// Included by linux_daemon_state.cpp: refuses to replace or delete a multi-GPU
// active.bin written by a daemon that runs several GPUs.
#pragma once

static bool keeps_multi_gpu_journal(int dirfd, const char* name, char* err, size_t errSize) {
    struct stat st = {};
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) return false;
        gc_snprintf(err, errSize, "cannot inspect daemon state: %s", strerror(errno));
        close(dirfd);
        return true;
    }
    if (!S_ISREG(st.st_mode) || linux_daemon_state_set_entry_count(st.st_size) < 2) return false;
    gc_snprintf(err, errSize, "daemon state holds %u GPU records; refusing to replace them",
                linux_daemon_state_set_entry_count(st.st_size));
    close(dirfd);
    return true;
}
