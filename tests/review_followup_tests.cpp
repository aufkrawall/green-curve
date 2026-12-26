// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// Post-0.27.0 review follow-ups (codes 6250-6289): the freshness refusal
// classification that tells "not renewed yet" from "wrong clock", the Linux
// atomic writer's path rules, and its create-only publish fallback chain
// (6280-6289).  All are pure, so they run on every host.
#include "update_freshness_policy.h"
#include "linux_atomic_write_policy.h"
#include "app_shared.h"
#include "config_sections_merge.h"
#include <errno.h>
#include <string.h>
#include <string>

static int freshness_status_tests() {
    const long long issued = 2000000000LL;
    const long long expires = issued + 100;
    const char envelope[] =
        "freshness=1\nissued=2000000000\nexpires=2000000100\nformat=1\n";
    const size_t size = sizeof(envelope) - 1;
    GcUpdateFreshness fresh = {};

    if (gc_update_fresh_parse_status(envelope, size, issued, &fresh) != GC_UPDATE_FRESH_OK ||
        fresh.manifestOffset == 0) return 6250;
    // At and after expiry: the publisher's renewal is overdue, not this clock.
    if (gc_update_fresh_parse_status(envelope, size, expires, &fresh) !=
        GC_UPDATE_FRESH_EXPIRED || fresh.manifestOffset != 0) return 6251;
    // Beyond the skew allowance: this PC's clock is behind.
    if (gc_update_fresh_parse_status(envelope, size,
            issued - GC_UPDATE_FRESH_CLOCK_SKEW - 1, &fresh) != GC_UPDATE_FRESH_FUTURE)
        return 6252;
    if (gc_update_fresh_parse_status(envelope, size, 0, &fresh) != GC_UPDATE_FRESH_NO_CLOCK)
        return 6253;
    const char legacy[] = "format=1\nversion=1.2.3\n";
    if (gc_update_fresh_parse_status(legacy, sizeof(legacy) - 1, issued, &fresh) !=
        GC_UPDATE_FRESH_MALFORMED || fresh.issued != 0) return 6254;
    GcUpdateFreshness tooLong = {issued, issued + GC_UPDATE_FRESH_MAX_LIFETIME + 1, 0};
    if (gc_update_fresh_time_status(&tooLong, issued) != GC_UPDATE_FRESH_BAD_LIFETIME)
        return 6255;
    // The bool API is exactly "status is OK", so every existing gate and
    // caller keeps its meaning.
    if (gc_update_fresh_time_valid(&fresh, issued) !=
        (gc_update_fresh_time_status(&fresh, issued) == GC_UPDATE_FRESH_OK)) return 6256;
    // Expired and wrong-clock must not read the same: one says "wait", the
    // other says "fix the clock", and that remedy is the reason they differ.
    const char* expiredText = gc_update_fresh_status_text(GC_UPDATE_FRESH_EXPIRED);
    const char* futureText = gc_update_fresh_status_text(GC_UPDATE_FRESH_FUTURE);
    if (!expiredText || !futureText || strcmp(expiredText, futureText) == 0 ||
        strstr(expiredText, "clock") || !strstr(futureText, "date and time")) return 6257;
    for (int status = GC_UPDATE_FRESH_OK; status <= GC_UPDATE_FRESH_EXPIRED; ++status) {
        const char* text = gc_update_fresh_status_text((GcUpdateFreshStatus)status);
        if (!text || !text[0] || strlen(text) >= 128) return 6258;
    }
    return 0;
}

static int atomic_write_path_tests() {
    std::string dir, name;
    // A bare file name is the current directory; it used to be refused.
    if (!linux_atomic_write_split("report.md", &dir, &name) ||
        dir != "." || name != "report.md") return 6260;
    if (!linux_atomic_write_split("/greencurve.ini", &dir, &name) ||
        dir != "/" || name != "greencurve.ini") return 6261;
    if (!linux_atomic_write_split("/home/u/.config/greencurve/greencurve.ini", &dir, &name) ||
        dir != "/home/u/.config/greencurve" || name != "greencurve.ini") return 6262;
    if (!linux_atomic_write_split("rel/dir/x.ini", &dir, &name) ||
        dir != "rel/dir" || name != "x.ini") return 6263;
    for (const char* bad : {"", "/", "dir/", "dir/.", "dir/..", ".", ".."}) {
        if (linux_atomic_write_split(bad, &dir, &name)) return 6264;
    }
    // The temp name stays inside NAME_MAX for the longest valid leaf.
    char temporary[LINUX_ATOMIC_WRITE_TEMP_PREFIX_MAX + 32] = {};
    std::string longest(255, 'a');
    if (!linux_atomic_write_temp_name(longest, 0xFFFFFFFFFFFFFFFFull, temporary,
                                      sizeof(temporary)) ||
        strlen(temporary) > 255 || temporary[0] != '.') return 6265;
    if (!linux_atomic_write_temp_name("x.ini", 0x1ull, temporary, sizeof(temporary)) ||
        strcmp(temporary, ".x.ini.tmp.0000000000000001") != 0) return 6266;
    if (linux_atomic_write_temp_name("x.ini", 1, temporary, 8)) return 6267;
    // Root follows only a root-owned link in a directory only root can change
    // (/home -> var/home); any other owner, or a shared writable parent such as
    // /tmp, keeps the link refused.
    if (!linux_output_directory_may_follow_link(0, 0, 040755u) ||
        !linux_output_directory_may_follow_link(0, 0, 040700u) ||
        linux_output_directory_may_follow_link(1000, 0, 040755u) ||
        linux_output_directory_may_follow_link(0, 1000, 040755u) ||
        linux_output_directory_may_follow_link(0, 0, 041777u) ||
        linux_output_directory_may_follow_link(0, 0, 040775u) ||
        linux_output_directory_may_follow_link(0, 0, 040757u)) return 6268;
    return 0;
}

// An unavailable no-replace rename can fall back only to a publish that
// also refuses atomically when another writer creates the destination.
static int atomic_write_publish_new_tests() {
    LinuxAtomicPublishMethod method = LINUX_ATOMIC_PUBLISH_LINK;
    auto publish = [&](int renameError, int linkError, int expectedLinkCalls) {
        int linkCalls = 0;
        const int result = linux_atomic_write_publish_new(
            [&]() { return renameError; },
            [&]() { ++linkCalls; return linkError; }, &method);
        return linkCalls == expectedLinkCalls ? result : -1;
    };
    if (publish(0, EPERM, 0) != 0 ||
        method != LINUX_ATOMIC_PUBLISH_RENAME_NOREPLACE) return 6280;
    if (publish(EEXIST, 0, 0) != EEXIST ||
        method != LINUX_ATOMIC_PUBLISH_NONE) return 6281;
    if (publish(EIO, 0, 0) != EIO ||
        method != LINUX_ATOMIC_PUBLISH_NONE) return 6282;
    if (publish(EINVAL, 0, 1) != 0 ||
        method != LINUX_ATOMIC_PUBLISH_LINK) return 6283;
    if (publish(ENOSYS, 0, 1) != 0 ||
        method != LINUX_ATOMIC_PUBLISH_LINK) return 6284;
    if (publish(EINVAL, EEXIST, 1) != EEXIST ||
        method != LINUX_ATOMIC_PUBLISH_NONE) return 6285;
    if (publish(EINVAL, EPERM, 1) != EPERM ||
        method != LINUX_ATOMIC_PUBLISH_NONE) return 6286;
    // The capability classifier names exactly the "cannot do it" answers.
    if (!linux_atomic_write_noreplace_unsupported(EINVAL) ||
        !linux_atomic_write_noreplace_unsupported(ENOSYS) ||
        linux_atomic_write_noreplace_unsupported(EEXIST) ||
        linux_atomic_write_noreplace_unsupported(EIO) ||
        linux_atomic_write_noreplace_unsupported(0)) return 6269;
    return 0;
}

static int string_copy_shim_tests() {
    char buf[16] = {};
    HRESULT hr = StringCchCopyA(buf, sizeof(buf), "hello");
    if (!SUCCEEDED(hr) || hr != S_OK || strcmp(buf, "hello") != 0) return 6270;

    hr = StringCchCopyA(buf, sizeof(buf), "");
    if (!SUCCEEDED(hr) || hr != S_OK || buf[0] != '\0') return 6271;

    const char exact15[] = "123456789012345";
    hr = StringCchCopyA(buf, sizeof(buf), exact15);
    if (!SUCCEEDED(hr) || hr != S_OK || strcmp(buf, exact15) != 0) return 6272;

    const char overlong[] = "12345678901234567890";
    hr = StringCchCopyA(buf, sizeof(buf), overlong);
    if (SUCCEEDED(hr) || !FAILED(hr) || hr != STRSAFE_E_INSUFFICIENT_BUFFER) return 6273;
    if (buf[sizeof(buf) - 1] != '\0' || strncmp(buf, overlong, sizeof(buf) - 1) != 0) return 6274;

    if (!FAILED(StringCchCopyA(buf, 0, "test"))) return 6275;

    if (!SUCCEEDED(S_OK) || FAILED(S_OK)) return 6276;
    if (!SUCCEEDED(S_FALSE) || FAILED(S_FALSE)) return 6277;

    return 0;
}

static int config_sections_merge_tests() {
    // 6287: appending a new section to a file lacking a trailing newline must
    // insert CRLF instead of fusing `key=val[new]`.
    const char* existingNoEol = "[keep]\r\nkey=val";
    const char* replacement = "[updated]\r\nx=1\r\n";
    const char* replaced[] = {"updated"};
    char* out = nullptr;
    size_t outLen = 0;
    if (!config_sections_merge_text(existingNoEol, strlen(existingNoEol),
            replacement, strlen(replacement), replaced, 1, &out, &outLen))
        return 6287;
    const bool ok6287 = out && strcmp(out, "[keep]\r\nkey=val\r\n[updated]\r\nx=1\r\n") == 0;
    free(out);
    if (!ok6287) return 6287;

    // 6288: replacing an existing section preserves unrelated sections cleanly
    // when the trailing preserved section also lacks a trailing newline.
    const char* mixed = "[updated]\r\nold=0\r\n[keep]\r\na=2";
    out = nullptr;
    outLen = 0;
    if (!config_sections_merge_text(mixed, strlen(mixed),
            replacement, strlen(replacement), replaced, 1, &out, &outLen))
        return 6288;
    const bool ok6288 = out && strcmp(out, "[keep]\r\na=2\r\n[updated]\r\nx=1\r\n") == 0;
    free(out);
    if (!ok6288) return 6288;

    // 6289: already newline-terminated preserved content does not gain an extra
    // spurious line break and empty replacement still terminates with CRLF.
    const char* withEol = "[keep]\r\na=2\r\n";
    out = nullptr;
    outLen = 0;
    if (!config_sections_merge_text(withEol, strlen(withEol),
            replacement, strlen(replacement), replaced, 1, &out, &outLen))
        return 6289;
    const bool ok6289 = out && strcmp(out, "[keep]\r\na=2\r\n[updated]\r\nx=1\r\n") == 0;
    free(out);
    if (!ok6289) return 6289;
    return 0;
}

int run_review_followup_tests() {
    if (int failure = freshness_status_tests()) return failure;
    if (int failure = atomic_write_path_tests()) return failure;
    if (int failure = atomic_write_publish_new_tests()) return failure;
    if (int failure = string_copy_shim_tests()) return failure;
    if (int failure = config_sections_merge_tests()) return failure;
    return 0;
}
