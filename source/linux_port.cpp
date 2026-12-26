// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT

#include "linux_port_internal.h"
#include "linux_config_path_policy.h"
#include "linux_atomic_write_policy.h"
#include "linux_output_directory.h"
#include "linux_debug_log.h"
#include "linux_config_lock.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/random.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <vector>

static int clamp_int(int value, int minimum, int maximum) {
    if (value < minimum) return minimum;
    if (value > maximum) return maximum;
    return value;
}

int clamp_percent(int value) {
    return clamp_int(value, 0, 100);
}

static std::string trim_copy(const std::string& value) {
    size_t start = 0;
    while (start < value.size() && (unsigned char)value[start] <= ' ') start++;
    size_t end = value.size();
    while (end > start && (unsigned char)value[end - 1] <= ' ') end--;
    return value.substr(start, end - start);
}

// trim_ascii, streqi_ascii, parse_int_strict, set_message and parse_fan_value
// used to be duplicated here, verbatim, so the shipping Linux binary ran a
// second copy that no regression test and no fuzz target ever reached.  They
// now come from config_text_utils.cpp, which is in LINUX_SOURCE_FILES and is
// compiled on both platforms.  Do not reintroduce local copies -- a source
// guard fails the build if this file defines any of them again.
//
// The fan-curve math (fan_curve_set_default / _normalize / _validate /
// _interpolate_percent / _format_summary, plus sort_enabled_points) was
// duplicated here too, and that copy had diverged in two ways that mattered:
// its fan_curve_normalize wrote past the end of the 8-point array whenever a
// config had fewer than two enabled points and more than six disabled ones
// (reachable from the daemon socket, linux_port_profiles.cpp and the TUI), and
// it rebuilt the degenerate case as a 2-point curve capped at 35% instead of
// the 5-point default that reaches 90%.  fan_curve.cpp is now linked instead;
// the same source guard covers these names.

void appendf(std::string* text, const char* fmt, ...) {
    if (!text || !fmt) return;
    char stackBuffer[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    // flawfinder: ignore -- declaration carries a printf-format compiler attribute.
    int written = vsnprintf(stackBuffer, sizeof(stackBuffer), fmt, ap);
    va_end(ap);
    if (written < 0) return;
    if ((size_t)written < sizeof(stackBuffer)) {
        text->append(stackBuffer, (size_t)written);
        return;
    }

    std::vector<char> heapBuffer((size_t)written + 1u, 0);
    va_start(ap, fmt);
    // flawfinder: ignore -- same compiler-checked format used for the sizing pass.
    vsnprintf(heapBuffer.data(), heapBuffer.size(), fmt, ap);
    va_end(ap);
    text->append(heapBuffer.data(), (size_t)written);
}

bool starts_with(const char* text, const char* prefix) {
    if (!text || !prefix) return false;
    size_t prefixLen = strlen(prefix);
    return strncmp(text, prefix, prefixLen) == 0;
}

bool argument_requires_value(int argc, int index) {
    return index >= 0 && index + 1 < argc;
}

static bool path_exists(const char* path) {
    struct stat st = {};
    return path && stat(path, &st) == 0;
}

std::string path_dirname(const std::string& path) {
    if (path.empty()) return std::string(".");
    size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return std::string(".");
    if (slash == 0) return std::string("/");
    return path.substr(0, slash);
}

std::string path_join(const std::string& left, const std::string& right) {
    if (left.empty()) return right;
    if (right.empty()) return left;
    if (left[left.size() - 1] == '/') return left + right;
    return left + "/" + right;
}

bool ensure_directory_recursive(const char* path, char* err, size_t errSize) {
    int directory = linux_open_output_directory(path, geteuid() == 0);
    if (directory < 0) {
        set_message(err, errSize, "Cannot create output directory %s (%s)", path, strerror(errno));
        return false;
    }
    close(directory);
    return true;
}

static bool read_text_file(const char* path, std::string* text, char* err, size_t errSize) {
    if (text) text->clear();
    if (!path || !text) return false;

    FILE* file = fopen(path, "rb");
    if (!file) {
        if (errno == ENOENT) return true;
        set_message(err, errSize, "Failed to open %s (%s)", path, strerror(errno));
        return false;
    }

    struct stat status = {};
    if (fstat(fileno(file), &status) == 0 &&
        status.st_size > LINUX_INI_MAX_BYTES) {
        set_message(err, errSize, "%s exceeds the %lld-byte INI limit",
                    path, (long long)LINUX_INI_MAX_BYTES);
        fclose(file);
        return false;
    }

    char buffer[4096] = {};
    for (;;) {
        size_t readCount = fread(buffer, 1, sizeof(buffer), file);
        if (readCount > 0) {
            if (text->size() + readCount > (size_t)LINUX_INI_MAX_BYTES) {
                set_message(err, errSize, "%s exceeds the %lld-byte INI limit",
                            path, (long long)LINUX_INI_MAX_BYTES);
                fclose(file);
                return false;
            }
            text->append(buffer, readCount);
        }
        if (readCount < sizeof(buffer)) {
            if (ferror(file)) {
                set_message(err, errSize, "Failed to read %s (%s)", path, strerror(errno));
                fclose(file);
                return false;
            }
            break;
        }
    }

    fclose(file);
    return true;
}

// Same discipline the daemon's own record writer uses (linux_daemon_state.cpp
// store_record_atomic): a CSPRNG temp name created with O_CREAT|O_EXCL so a
// planted file can never be opened, O_NOFOLLOW so a planted symlink is not
// followed, and a renameat() against a dirfd rather than a rename() by name.
//
// The version this replaced used a fixed "<path>.tmp" name and fopen("wb"),
// which FOLLOWS a symlink and truncates whatever it points at.  Reachable as
// root: `sudo greencurve --config <attacker-dir>/x.ini --save-config` (or any
// command carrying --gpu, which re-saves the GPU selection) writes through
// that helper as root.  The directory is the caller's choice, so a symlink
// planted there first would have redirected a root write.
static bool write_all_fd(int fd, const void* data, size_t size) {
    const unsigned char* bytes = (const unsigned char*)data;
    size_t written = 0;
    while (written < size) {
        ssize_t count = write(fd, bytes + written, size - written);
        if (count > 0) { written += (size_t)count; continue; }
        if (count < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

bool write_text_file_atomic(const char* path, const std::string& data, char* err, size_t errSize,
    bool* existingDestination) {
    if (existingDestination) *existingDestination = false;
    if (!path || !*path) {
        set_message(err, errSize, "Invalid output path");
        return false;
    }

    std::string dir, name;
    if (!linux_atomic_write_split(path, &dir, &name)) {
        set_message(err, errSize, "Output path has no file name: %s", path);
        return false;
    }
    int dirfd = linux_open_output_directory(dir.c_str(), geteuid() == 0);
    if (dirfd < 0) {
        set_message(err, errSize, "Cannot open %s (%s)", dir.c_str(), strerror(errno));
        return false;
    }

    bool written = false;
    bool failed = false;
    // Retries cover a temp-name COLLISION only.  A write, sync or rename
    // failure is a real I/O error that a new name will not cure.
    for (unsigned int attempt = 0; attempt < 16 && !written && !failed; ++attempt) {
        gc_u64 suffix = 0;
        ssize_t gotRand = 0;
        do {
            gotRand = getrandom(&suffix, sizeof(suffix), 0);
        } while (gotRand < 0 && errno == EINTR);
        if (gotRand != (ssize_t)sizeof(suffix)) {
            set_message(err, errSize, "Cannot generate a temp name (%s)", strerror(errno));
            break;
        }
        char temporary[LINUX_ATOMIC_WRITE_TEMP_PREFIX_MAX + 32] = {};
        if (!linux_atomic_write_temp_name(name, (unsigned long long)suffix,
                                          temporary, sizeof(temporary))) {
            set_message(err, errSize, "Cannot form a temp name for %s", path);
            break;
        }
        int fd = openat(dirfd, temporary,
                        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            set_message(err, errSize, "Cannot create %s (%s)", temporary, strerror(errno));
            break;
        }
        const char* step = "write";
        bool ok = write_all_fd(fd, data.data(), data.size());
        if (ok) { step = "sync"; ok = fsync(fd) == 0; }
        int ioError = ok ? 0 : errno;
        if (close(fd) != 0 && ok) { step = "close"; ok = false; ioError = errno; }
        if (ok) {
            step = "rename";
            if (existingDestination != nullptr) {
                // Some mounts lack RENAME_NOREPLACE; an atomic hard link
                // is the only fallback that can preserve a concurrent save.
                LinuxAtomicPublishMethod method = LINUX_ATOMIC_PUBLISH_NONE;
                ioError = linux_atomic_write_publish_new(
                    [&]() { return syscall(SYS_renameat2, dirfd, temporary, dirfd,
                                           name.c_str(), RENAME_NOREPLACE) == 0 ? 0 : errno; },
                    [&]() { return linkat(dirfd, temporary, dirfd, name.c_str(), 0) == 0
                                       ? 0 : errno; },
                    &method);
                ok = ioError == 0;
                *existingDestination = ioError == EEXIST;
                step = "publish without replacing";
                if (method != LINUX_ATOMIC_PUBLISH_RENAME_NOREPLACE) {
                    linux_debug_logf("write_text_file_atomic: create-only publish used %s (result=%d)\n",
                                     method == LINUX_ATOMIC_PUBLISH_LINK ? "link" : "none", ioError);
                }
                // link() leaves the temporary behind; it is a second name for
                // the published file, so removing it is cleanup, not data loss.
                if (ok && method == LINUX_ATOMIC_PUBLISH_LINK)
                    (void)unlinkat(dirfd, temporary, 0);
            } else {
                ok = renameat(dirfd, temporary, dirfd, name.c_str()) == 0;
                if (!ok) ioError = errno;
            }
        }
        if (ok) {
            written = true;
            // Durability of the rename itself, as the daemon's record writer
            // does.  Best effort: the replacement is already complete and
            // visible, and this TU has no logger that would not draw over the
            // TUI, so a failure here is not reported as a failed save.
            (void)fsync(dirfd);
        } else {
            failed = true;
            set_message(err, errSize, "Failed to %s %s (%s)", step, path,
                        strerror(ioError));
            unlinkat(dirfd, temporary, 0);
        }
    }
    close(dirfd);
    if (!written && err && errSize && !err[0]) {
        set_message(err, errSize, "Failed to write %s", path);
    }
    return written;
}

static IniSection* find_section(IniDocument* doc, const char* name) {
    if (!doc || !name) return nullptr;
    for (IniSection& section : doc->sections) {
        if (section.name == name) return &section;
    }
    return nullptr;
}

static const IniSection* find_section(const IniDocument* doc, const char* name) {
    if (!doc || !name) return nullptr;
    for (const IniSection& section : doc->sections) {
        if (section.name == name) return &section;
    }
    return nullptr;
}

static IniSection* get_or_create_section(IniDocument* doc, const char* name) {
    IniSection* existing = find_section(doc, name);
    if (existing) return existing;
    doc->sections.push_back(IniSection());
    doc->sections.back().name = name ? name : "";
    return &doc->sections.back();
}

static IniEntry* find_entry(IniSection* section, const char* key) {
    if (!section || !key) return nullptr;
    for (IniEntry& entry : section->entries) {
        if (entry.key == key) return &entry;
    }
    return nullptr;
}

static const IniEntry* find_entry(const IniSection* section, const char* key) {
    if (!section || !key) return nullptr;
    for (const IniEntry& entry : section->entries) {
        if (entry.key == key) return &entry;
    }
    return nullptr;
}

bool load_ini_document(const char* path, IniDocument* doc, char* err, size_t errSize) {
    if (!doc) return false;
    doc->sections.clear();

    std::string text;
    if (!read_text_file(path, &text, err, errSize)) return false;
    if (text.empty()) return true;
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        text = text.substr(3);
    }

    IniSection* current = nullptr;
    size_t offset = 0;
    while (offset <= text.size()) {
        size_t lineEnd = text.find('\n', offset);
        std::string line = lineEnd == std::string::npos ? text.substr(offset) : text.substr(offset, lineEnd - offset);
        if (!line.empty() && line[line.size() - 1] == '\r') line.resize(line.size() - 1);
        line = trim_copy(line);
        if (!line.empty() && line[0] != ';' && line[0] != '#') {
            if (line.size() >= 2 && line[0] == '[' && line[line.size() - 1] == ']') {
                std::string name = trim_copy(line.substr(1, line.size() - 2));
                if (!find_section(doc, name.c_str()) &&
                    doc->sections.size() >= LINUX_INI_MAX_SECTIONS) {
                    set_message(err, errSize, "INI has too many sections");
                    return false;
                }
                current = get_or_create_section(doc, name.c_str());
            } else {
                size_t eq = line.find('=');
                if (eq != std::string::npos) {
                    if (!current) {
                        if (!find_section(doc, "") &&
                            doc->sections.size() >= LINUX_INI_MAX_SECTIONS) {
                            set_message(err, errSize, "INI has too many sections");
                            return false;
                        }
                        current = get_or_create_section(doc, "");
                    }
                    if (current->entries.size() >=
                        LINUX_INI_MAX_ENTRIES_PER_SECTION) {
                        set_message(err, errSize,
                                    "INI section has too many entries");
                        return false;
                    }
                    IniEntry entry;
                    entry.key = trim_copy(line.substr(0, eq));
                    entry.value = trim_copy(line.substr(eq + 1));
                    current->entries.push_back(entry);
                }
            }
        }
        if (lineEnd == std::string::npos) break;
        offset = lineEnd + 1;
    }

    return true;
}

void set_section_value(IniDocument* doc, const char* sectionName, const char* key, const char* value) {
    IniSection* section = get_or_create_section(doc, sectionName);
    IniEntry* entry = find_entry(section, key);
    if (!entry) {
        section->entries.push_back(IniEntry());
        entry = &section->entries.back();
        entry->key = key ? key : "";
    }
    entry->value = value ? value : "";
}

void set_section_int(IniDocument* doc, const char* sectionName, const char* key, int value) {
    char buffer[64] = {};
    snprintf(buffer, sizeof(buffer), "%d", value);
    set_section_value(doc, sectionName, key, buffer);
}

void replace_section(IniDocument* doc, const char* sectionName, const std::vector<IniEntry>& entries) {
    IniSection* section = get_or_create_section(doc, sectionName);
    section->entries = entries;
}

bool section_has_keys(const IniDocument* doc, const char* sectionName) {
    const IniSection* section = find_section(doc, sectionName);
    return section && !section->entries.empty();
}

void format_slot_sections(int slot, char (&controls)[32], char (&curve)[32], char (&fan)[32]) {
    snprintf(controls, sizeof(controls), "profile%d", slot);
    snprintf(curve, sizeof(curve), "profile%d_curve", slot);
    snprintf(fan, sizeof(fan), "profile%d_fan_curve", slot);
}

bool find_saved_slot_sections(const IniDocument* doc, int slot,
                              char (&controls)[32], char (&curve)[32], char (&fan)[32]) {
    format_slot_sections(slot, controls, curve, fan);
    if (section_has_keys(doc, controls) || section_has_keys(doc, curve) || section_has_keys(doc, fan))
        return true;
    // Older configurations wrote slot 1 under these unnumbered section names.
    if (slot != CONFIG_DEFAULT_SLOT ||
        !(section_has_keys(doc, "controls") || section_has_keys(doc, "curve") || section_has_keys(doc, "fan_curve")))
        return false;
    snprintf(controls, sizeof(controls), "controls");
    snprintf(curve, sizeof(curve), "curve");
    snprintf(fan, sizeof(fan), "fan_curve");
    return true;
}

bool load_saved_profile_slots(const char* path, bool (&saved)[CONFIG_NUM_SLOTS],
                              char* err, size_t errSize) {
    for (bool& occupied : saved) occupied = false;
    IniDocument doc;
    if (!load_ini_document(path, &doc, err, errSize)) return false;
    for (int slot = 1; slot <= CONFIG_NUM_SLOTS; ++slot) {
        char controls[32] = {}, curve[32] = {}, fan[32] = {};
        saved[slot - 1] = find_saved_slot_sections(&doc, slot, controls, curve, fan);
    }
    return true;
}

std::string get_section_value(const IniDocument* doc, const char* sectionName, const char* key) {
    const IniSection* section = find_section(doc, sectionName);
    const IniEntry* entry = find_entry(section, key);
    if (!entry) return std::string();
    return entry->value;
}

int get_section_int(const IniDocument* doc, const char* sectionName, const char* key, int defaultValue) {
    std::string value = get_section_value(doc, sectionName, key);
    if (value.empty()) return defaultValue;
    int parsed = 0;
    return parse_int_strict(value.c_str(), &parsed) ? parsed : defaultValue;
}

bool save_ini_document(const char* path, const IniDocument& doc, char* err, size_t errSize) {
    std::string out;
    for (size_t i = 0; i < doc.sections.size(); i++) {
        const IniSection& section = doc.sections[i];
        if (!section.name.empty()) appendf(&out, "[%s]\n", section.name.c_str());
        for (const IniEntry& entry : section.entries) {
            appendf(&out, "%s=%s\n", entry.key.c_str(), entry.value.c_str());
        }
        if (i + 1 < doc.sections.size()) out += "\n";
    }
    return write_text_file_atomic(path, out, err, errSize);
}

const char* fan_mode_label(int mode) {
    switch (mode) {
        case FAN_MODE_FIXED: return "Fixed";
        case FAN_MODE_CURVE: return "Curve";
        default: return "Auto";
    }
}

const char* fan_mode_to_config_value(int mode) {
    switch (mode) {
        case FAN_MODE_FIXED: return "fixed";
        case FAN_MODE_CURVE: return "curve";
        default: return "auto";
    }
}

bool parse_fan_mode_config_value(const char* text, int* mode) {
    if (!text || !*text || !mode) return false;
    if (streqi_ascii(text, "auto") || streqi_ascii(text, "default")) {
        *mode = FAN_MODE_AUTO;
        return true;
    }
    if (streqi_ascii(text, "fixed") || streqi_ascii(text, "manual")) {
        *mode = FAN_MODE_FIXED;
        return true;
    }
    if (streqi_ascii(text, "curve")) {
        *mode = FAN_MODE_CURVE;
        return true;
    }
    return false;
}

// initialize_desired_settings_defaults() and normalize_desired_settings_for_ui()
// moved to desired_settings_ui_policy.h so the pure regression harness can pin
// their clamps; linux_port.cpp is not part of that harness.

bool desired_has_any_action(const DesiredSettings* desired) {
    if (!desired) return false;
    // hasLock counts: a lock-only profile carries no curve points or offsets
    // but still demands a curve-tail lock apply.
    if (desired->hasGpuOffset || desired->hasMemOffset || desired->hasPowerLimit || desired->hasFan || desired->hasLock) return true;
    for (int i = 0; i < VF_NUM_POINTS; i++) {
        if (desired_curve_point_present(desired, i)) return true;
    }
    return false;
}

bool get_executable_path(char* dst, size_t dstSize) {
    if (!dst || dstSize == 0) return false;
    // flawfinder: ignore -- kernel-owned /proc/self/exe; bounds and NUL termination checked.
    ssize_t readCount = readlink("/proc/self/exe", dst, dstSize);
    if (readCount < 0) return false;
    if (readCount >= (ssize_t)dstSize) return false;
    dst[readCount] = 0;
    return true;
}

bool default_linux_config_path(char* dst, size_t dstSize) {
    if (!dst || dstSize == 0) return false;
    char exePath[LINUX_PATH_MAX] = {};
    std::string exeDir;
    bool hasLocalConfig = false;
    if (get_executable_path(exePath, sizeof(exePath))) {
        exeDir = path_dirname(exePath);
        std::string localCandidate = path_join(exeDir, CONFIG_FILE_NAME);
        struct stat st = {};
        if (stat(localCandidate.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            hasLocalConfig = true;
        }
    }

    const char* xdgConfig = getenv("XDG_CONFIG_HOME");
    const char* home = getenv("HOME");
    if (!home || !home[0]) {
        struct passwd* pw = getpwuid(getuid());
        if (pw && pw->pw_dir && pw->pw_dir[0]) home = pw->pw_dir;
    }

    if (!linux_resolve_default_config_path(exeDir.c_str(), hasLocalConfig,
                                           xdgConfig, home, dst, dstSize)) {
        return false;
    }

    std::string dir = path_dirname(dst);
    if (!dir.empty() && dir != "." && dir != "/") {
        std::string parent = path_dirname(dir);
        if (!parent.empty() && parent != "." && parent != "/") {
            mkdir(parent.c_str(), 0755);
        }
        mkdir(dir.c_str(), 0700);
    }

    return true;
}

int load_linux_ui_int(const char* configPath, const char* key, int defaultValue) {
    if (!configPath || !configPath[0] || !key) return defaultValue;
    IniDocument doc;
    char err[128] = {};
    if (!load_ini_document(configPath, &doc, err, sizeof(err))) return defaultValue;
    return get_section_int(&doc, "ui", key, defaultValue);
}

// Same lock and atomic write as a profile save, so a preference never races a
// concurrent profile write or loses another key.
bool save_linux_ui_int(const char* configPath, const char* key, int value,
                       char* err, size_t errSize) {
    if (!configPath || !configPath[0] || !key) {
        set_message(err, errSize, "No config path");
        return false;
    }
    LinuxConfigLock storageLock(configPath, err, errSize);
    if (!storageLock.locked()) return false;
    IniDocument doc;
    if (!load_ini_document(configPath, &doc, err, errSize)) return false;
    set_section_int(&doc, "ui", key, value);
    return save_ini_document(configPath, doc, err, errSize);
}
