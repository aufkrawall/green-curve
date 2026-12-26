// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// One bounded read of terminal input. The descriptor is a parameter so the
// regression harness can drive the real end-of-input path; the TUI passes stdin.
#pragma once

#include <errno.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "linux_debug_log.h"
#include "linux_tui_internal.h"

// True when bytes arrived. End of input or a dead terminal clears `running`.
static inline bool tui_read_input_from(int fd, TuiState* state) {
    if (!state) return false;
    fd_set readSet;
    FD_ZERO(&readSet);
    FD_SET(fd, &readSet);
    timeval timeout = {0, 100000};
    int ready = select(fd + 1, &readSet, nullptr, nullptr, &timeout);
    if (ready < 0) {
        if (errno != EINTR) {
            linux_debug_logf("tui: stdin select failed (%s); exiting", strerror(errno));
            state->running = false;
        }
        return false;
    }
    if (ready == 0) return false;
    char bytes[256] = {};
    ssize_t count = read(fd, bytes, sizeof(bytes));
    if (count == 0) {
        // Closed terminal / EOF: exit cleanly instead of spinning select() at 100% CPU.
        linux_debug_logf("tui: stdin EOF; exiting cleanly");
        state->running = false;
        return false;
    }
    if (count < 0) {
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            linux_debug_logf("tui: stdin read failed (%s); exiting", strerror(errno));
            state->running = false;
        }
        return false;
    }
    state->inputBuffer.append(bytes, (size_t)count);
    return true;
}
