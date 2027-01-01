// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// linux_sim_transport.h -- a real AF_UNIX socket between the production Linux
// client and the production daemon loop, inside one test process.
//
// linux_daemon.cpp is compiled with its own connect/framing/deadline/recovery
// code and its own accept loop.  Only two things are substituted: the socket
// path (a private temporary directory), and thin wrappers around connect, poll,
// read and send that cut transfers into small pieces or break one exchange at a
// chosen place.  A "timeout" advances the virtual clock instead of waiting.
//
// Lost answers are injected after the daemon closed the connection, so the
// request is known to have been handled: no sleeps, no races.

#ifndef GREEN_CURVE_TESTS_LINUX_SIM_TRANSPORT_H
#define GREEN_CURVE_TESTS_LINUX_SIM_TRANSPORT_H

#if !defined(_WIN32)

#include "linux_daemon.h"
#include "sim_virtual_world.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace linux_sim_net {

enum Fault {
    FAULT_NONE,
    FAULT_REFUSE_CONNECT,   // never reached the daemon
    FAULT_BREAK_REQUEST,    // half a request, then the connection breaks
    FAULT_LOSE_RESPONSE,    // handled, connection closed without an answer
    FAULT_CUT_RESPONSE,     // handled, half an answer
    FAULT_SILENT_RESPONSE,  // handled, answer never arrives before the deadline
};

// Used by the test's own thread, except where noted.
struct Net {
    char directory[64] = {};
    char path[104] = {};
    // Applies to the next `faultExchanges` client connections.
    Fault fault = FAULT_NONE;
    int faultExchanges = 0;
    // Leave state reads alone, so a test breaks an Apply and its outcome
    // queries but not the refresh that follows.
    bool faultSparesReads = false;
    std::atomic<size_t> chunk{0};  // 0: no limit; the daemon's thread reads it too

    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    bool serverIdle = false;
    bool serverStopped = true;
    std::atomic<bool> stallPeers{false};  // server side: an unfinished frame times out now

    // The client exchange in progress.
    Fault active = FAULT_NONE;
    size_t sent = 0;
    size_t received = 0;
    int exchanges = 0;
    int mutationsSubmitted = 0;
    // The last complete request a client sent, as bytes on the wire.
    unsigned char frame[sizeof(ServiceRequest)] = {};
    ServiceRequest lastMutation = {};
};

inline Net& net() { static Net n; return n; }
inline bool& server_thread() { static thread_local bool s = false; return s; }
inline const char* socket_path() { return net().path[0] ? net().path : "/nonexistent/greencurve.sock"; }

inline void drain_until_closed(int fd) {
    char scratch[4096];
    for (;;) {
        struct pollfd p = {fd, POLLIN, 0};
        if (::poll(&p, 1, 10000) <= 0) return;  // bounded even if the daemon died
        const ssize_t n = ::read(fd, scratch, sizeof(scratch));
        if (n > 0 || (n < 0 && (errno == EINTR || errno == EAGAIN))) continue;
        return;
    }
}

inline int sim_connect(int fd, const struct sockaddr* address, socklen_t size) {
    Net& n = net();
    n.sent = n.received = 0;
    n.active = FAULT_NONE;
    ++n.exchanges;
    if (n.fault == FAULT_REFUSE_CONNECT && n.faultExchanges > 0) {
        --n.faultExchanges;
        errno = ECONNREFUSED;
        return -1;
    }
    return ::connect(fd, address, size);
}

inline ssize_t sim_send(int fd, const void* data, size_t length, int flags) {
    Net& n = net();
    const bool wholeHeader = length >= sizeof(gc_u32) * 3;  // what the caller has, not one piece of it
    const size_t chunk = n.chunk;
    if (chunk && length > chunk && !(flags & MSG_DONTWAIT)) length = chunk;
    if (server_thread()) return ::send(fd, data, length, flags);
    if (n.sent == 0 && wholeHeader) {
        gc_u32 command = 0;
        std::memcpy(&command, static_cast<const char*>(data) + offsetof(ServiceRequest, command),
                    sizeof(command));
        if (command == SERVICE_CMD_APPLY || command == SERVICE_CMD_RESET) ++n.mutationsSubmitted;
        if (n.fault != FAULT_NONE && n.faultExchanges > 0 &&
            !(n.faultSparesReads && command == SERVICE_CMD_GET_SNAPSHOT)) {
            n.active = n.fault;
            --n.faultExchanges;
        }
    }
    if (n.active == FAULT_BREAK_REQUEST) {
        if (n.sent >= sizeof(ServiceRequest) / 2) {
            ::shutdown(fd, SHUT_WR);
            errno = EPIPE;
            return -1;
        }
        if (length > sizeof(ServiceRequest) / 2) length = sizeof(ServiceRequest) / 2;
    }
    const ssize_t count = ::send(fd, data, length, flags);
    if (count > 0) {
        if (n.sent + (size_t)count <= sizeof(n.frame)) std::memcpy(n.frame + n.sent, data, (size_t)count);
        n.sent += (size_t)count;
        if (n.sent == sizeof(n.frame)) {
            ServiceRequest request;
            std::memcpy(&request, n.frame, sizeof(request));
            if (request.command == SERVICE_CMD_APPLY || request.command == SERVICE_CMD_RESET) n.lastMutation = request;
        }
    }
    return count;
}

inline ssize_t sim_read(int fd, void* data, size_t length) {
    Net& n = net();
    const size_t chunk = n.chunk;
    if (chunk && length > chunk) length = chunk;
    if (server_thread()) return ::read(fd, data, length);
    if (n.active == FAULT_LOSE_RESPONSE ||
        (n.active == FAULT_CUT_RESPONSE && n.received >= sizeof(ServiceResponse) / 2)) {
        drain_until_closed(fd);
        return 0;
    }
    if (n.active == FAULT_CUT_RESPONSE && length > sizeof(ServiceResponse) / 2)
        length = sizeof(ServiceResponse) / 2;
    const ssize_t count = ::read(fd, data, length);
    if (count > 0) n.received += (size_t)count;
    return count;
}

inline int sim_poll(struct pollfd* fds, nfds_t count, int timeoutMs) {
    Net& n = net();
    if (server_thread()) {
        const bool idle = count == 2;  // listener + stop pipe
        if (idle) {
            pthread_mutex_lock(&n.mu);
            n.serverIdle = true;
            pthread_cond_broadcast(&n.cond);
            pthread_mutex_unlock(&n.mu);
        } else if (n.stallPeers && (fds[0].events & POLLIN)) {
            const int now = ::poll(fds, count, 0);
            if (now != 0) return now;
            if (gc_sim::active_world() && timeoutMs > 0)
                gc_sim::active_world()->advance_time((unsigned long long)timeoutMs + 1ull);
            return 0;
        }
        const int ready = ::poll(fds, count, timeoutMs);
        if (idle) {
            pthread_mutex_lock(&n.mu);
            n.serverIdle = false;
            pthread_mutex_unlock(&n.mu);
        }
        return ready;
    }
    if (n.active == FAULT_SILENT_RESPONSE && count == 1 && (fds[0].events & POLLIN)) {
        drain_until_closed(fds[0].fd);
        if (gc_sim::active_world() && timeoutMs > 0)
            gc_sim::active_world()->advance_time((unsigned long long)timeoutMs + 1ull);
        return 0;
    }
    return ::poll(fds, count, timeoutMs);
}

}  // namespace linux_sim_net

// Plain names: production code also uses `read` for locals and parameters.
static inline int gc_sim_connect(int fd, const struct sockaddr* a, socklen_t n) { return linux_sim_net::sim_connect(fd, a, n); }
static inline int gc_sim_poll(struct pollfd* f, nfds_t n, int ms) { return linux_sim_net::sim_poll(f, n, ms); }
static inline ssize_t gc_sim_read(int fd, void* b, size_t n) { return linux_sim_net::sim_read(fd, b, n); }
static inline ssize_t gc_sim_send(int fd, const void* b, size_t n, int f) { return linux_sim_net::sim_send(fd, b, n, f); }

#undef GC_DAEMON_SOCKET_PATH
#define GC_DAEMON_SOCKET_PATH linux_sim_net::socket_path()

#endif  // !defined(_WIN32)
#endif  // GREEN_CURVE_TESTS_LINUX_SIM_TRANSPORT_H
