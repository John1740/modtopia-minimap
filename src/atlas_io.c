/* SPDX-License-Identifier: MIT */
#include "atlas_io.h"
#include "game_layout.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

bool atlas_path_join(AtlasPath out[ATLAS_PATH], const AtlasPath *dir, const char *name) {
    const int n = swprintf(out, ATLAS_PATH, L"%ls/%hs", dir, name);
    return n >= 0 && n < ATLAS_PATH;
}

bool atlas_path_is_directory(const AtlasPath *path) {
    const DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

FILE *atlas_open_read(const AtlasPath *path) { return _wfopen(path, L"rb"); }
int atlas_seek(FILE *file, int64_t offset, int origin) { return _fseeki64(file, offset, origin); }
int64_t atlas_tell(FILE *file) { return _ftelli64(file); }

bool atlas_rom_path(AtlasPath path[ATLAS_PATH]) {
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        for (int i = 1; i + 1 < argc; ++i) {
            if (!wcscmp(argv[i], L"--romfs") && wcslen(argv[i + 1]) < ATLAS_PATH) {
                wcscpy(path, argv[i + 1]);
                LocalFree(argv);
                return true;
            }
        }
        LocalFree(argv);
    }
    DWORD n = GetEnvironmentVariableW(L"DM_ROMFS", path, ATLAS_PATH);
    if (n && n < ATLAS_PATH) return true;
    wchar_t exe[ATLAS_PATH], ini[ATLAS_PATH], configured[ATLAS_PATH];
    n = GetModuleFileNameW(NULL, exe, ATLAS_PATH);
    if (!n || n >= ATLAS_PATH) return false;
    wchar_t *slash = wcsrchr(exe, L'\\');
    if (!slash) return false;
    *slash = 0;
    if (!atlas_path_join(ini, exe, "pkp.ini")) return false;
    n = GetPrivateProfileStringW(L"fs", L"romfs", L"", configured, ATLAS_PATH, ini);
    if (!n || n >= ATLAS_PATH - 1) return false;
    if (configured[0] == L'\\' || (n > 1 && configured[1] == L':')) {
        wcscpy(path, configured);
        return true;
    }
    const int written = swprintf(path, ATLAS_PATH, L"%ls\\%ls", exe, configured);
    return written >= 0 && written < ATLAS_PATH;
}

static bool cache_directory(AtlasPath dir[ATLAS_PATH]) {
    wchar_t local[ATLAS_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, ATLAS_PATH);
    return n && n < ATLAS_PATH && atlas_path_join(dir, local, "Modtopia/minimap/assets");
}

#else
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

bool atlas_path_join(AtlasPath out[ATLAS_PATH], const AtlasPath *dir, const char *name) {
    const int n = snprintf(out, ATLAS_PATH, "%s/%s", dir, name);
    return n >= 0 && n < ATLAS_PATH;
}

bool atlas_path_is_directory(const AtlasPath *path) {
    struct stat status;
    return stat(path, &status) == 0 && S_ISDIR(status.st_mode);
}

FILE *atlas_open_read(const AtlasPath *path) { return fopen(path, "rb"); }
int atlas_seek(FILE *file, int64_t offset, int origin) { return fseeko(file, offset, origin); }
int64_t atlas_tell(FILE *file) { return ftello(file); }

static bool copy_path(char out[ATLAS_PATH], const char *value) {
    if (!value || !*value || strlen(value) >= ATLAS_PATH) return false;
    strcpy(out, value);
    return true;
}

static bool command_rom_path(char path[ATLAS_PATH]) {
    FILE *file = fopen("/proc/self/cmdline", "rb");
    if (!file) return false;
    char *arg = NULL;
    size_t capacity = 0;
    bool found = false;
    while (getdelim(&arg, &capacity, 0, file) > 0) {
        if (strcmp(arg, "--romfs")) continue;
        found = getdelim(&arg, &capacity, 0, file) > 0 && copy_path(path, arg);
        break;
    }
    free(arg);
    fclose(file);
    return found;
}

static char *trim(char *value) {
    while (isspace((unsigned char)*value)) ++value;
    char *end = value + strlen(value);
    while (end > value && isspace((unsigned char)end[-1])) --end;
    *end = '\0';
    return value;
}

static bool config_rom_path(const char *ini, const char *directory, char path[ATLAS_PATH]) {
    FILE *file = fopen(ini, "r");
    if (!file) return false;
    char *line = NULL;
    size_t capacity = 0;
    bool filesystem = false, found = false;
    while (getline(&line, &capacity, file) >= 0) {
        char *key = trim(line);
        if (!*key || *key == ';' || *key == '#') continue;
        if (*key == '[') {
            char *end = strchr(key, ']');
            if (end) *end = '\0';
            filesystem = end && !strcmp(trim(key + 1), "fs");
            continue;
        }
        char *value = strchr(key, '=');
        if (!filesystem || !value) continue;
        *value++ = '\0';
        if (strcmp(trim(key), "romfs")) continue;
        value = trim(value);
        const size_t n = strlen(value);
        if (n >= 2 && (*value == '"' || *value == '\'') && value[n - 1] == *value) {
            value[n - 1] = '\0';
            ++value;
        }
        if (*value) found = *value == '/' ? copy_path(path, value) :
                                                         atlas_path_join(path, directory, value);
        break;
    }
    free(line);
    fclose(file);
    return found;
}

bool atlas_rom_path(AtlasPath path[ATLAS_PATH]) {
    if (command_rom_path(path) || copy_path(path, getenv("DM_ROMFS"))) return true;
    char exe[ATLAS_PATH], ini[ATLAS_PATH];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n < 0 || (size_t)n >= sizeof exe - 1) return false;
    exe[n] = '\0';
    char *slash = strrchr(exe, '/');
    if (!slash) return false;
    *slash = '\0';
    if (atlas_path_join(ini, exe, "pkp.ini") && config_rom_path(ini, exe, path)) return true;
    char cwd[ATLAS_PATH];
    return getcwd(cwd, sizeof cwd) && atlas_path_join(ini, cwd, "pkp.ini") &&
           config_rom_path(ini, cwd, path);
}

static bool cache_directory(AtlasPath dir[ATLAS_PATH]) {
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg == '/') return atlas_path_join(dir, xdg, "modtopia/minimap/assets");
    const char *home = getenv("HOME");
    return home && *home == '/' && atlas_path_join(dir, home, ".cache/modtopia/minimap/assets");
}

static bool make_directories(char *directory) {
    for (char *sep = directory + 1; ; ++sep) {
        if (*sep != '/' && *sep != '\0') continue;
        const char saved = *sep;
        *sep = '\0';
        const bool ok = mkdir(directory, 0700) == 0 ||
                        (errno == EEXIST && atlas_path_is_directory(directory));
        *sep = saved;
        if (!ok || !saved) return ok;
    }
}
#endif

/* The cache holds one atlas. Bump the number whenever atlas_build.c draws anything
   differently: the new build then writes a new file and removes the older ones.
   Each game version has its own file (pokopia-<version>-atlas-v<n>.bin). */
#define ATLAS_CACHE_VERSION "13"
typedef struct { char prefix[48], file[64]; } CacheName;
static CacheName cache_name(void) {
    CacheName name;
    snprintf(name.prefix, sizeof name.prefix, "pokopia-%s-atlas-v", G->version);
    snprintf(name.file, sizeof name.file, "%s" ATLAS_CACHE_VERSION ".bin", name.prefix);
    return name;
}

static bool cache_paths(AtlasPath dir[ATLAS_PATH], AtlasPath file[ATLAS_PATH]) {
    return cache_directory(dir) && atlas_path_join(file, dir, cache_name().file);
}

/* An older atlas (our prefix, .bin) or the temporary file of an interrupted write
   (.tmp on Windows, .atlas-XXXXXX elsewhere). Called after the current file is in place. */
static bool stale_name(const char *name) {
    const CacheName ours = cache_name();
    const size_t n = strlen(name), prefix = strlen(ours.prefix);
    if (!strcmp(name, ours.file)) return false;
    if (n > prefix + 4 && !strncmp(name, ours.prefix, prefix))
        return !strcmp(name + n - 4, ".bin") || !strcmp(name + n - 4, ".tmp");
    return !strncmp(name, ".atlas-", 7);
}

#ifdef _WIN32
static void prune_cache(const AtlasPath *dir) {
    AtlasPath pattern[ATLAS_PATH], path[ATLAS_PATH];
    if (!atlas_path_join(pattern, dir, "*")) return;
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern, &found);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        char name[260];
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const int n = WideCharToMultiByte(CP_UTF8, 0, found.cFileName, -1, name, sizeof name, NULL, NULL);
        if (n <= 0 || !stale_name(name)) continue;
        if (swprintf(path, ATLAS_PATH, L"%ls/%ls", dir, found.cFileName) > 0) DeleteFileW(path);
    } while (FindNextFileW(search, &found));
    FindClose(search);
}
#else
static void prune_cache(const AtlasPath *dir) {
    DIR *listing = opendir(dir);
    if (!listing) return;
    AtlasPath path[ATLAS_PATH];
    for (struct dirent *entry; (entry = readdir(listing));)
        if (stale_name(entry->d_name) && atlas_path_join(path, dir, entry->d_name)) unlink(path);
    closedir(listing);
}
#endif

FILE *atlas_cache_read(void) {
    AtlasPath dir[ATLAS_PATH], file[ATLAS_PATH];
    return cache_paths(dir, file) ? atlas_open_read(file) : NULL;
}

bool atlas_cache_write(const uint8_t *bytes, size_t size) {
    AtlasPath dir[ATLAS_PATH], file[ATLAS_PATH], pending[ATLAS_PATH];
    if (!cache_paths(dir, file)) return false;
#ifdef _WIN32
    /* SHCreateDirectoryExW rejects forward slashes (ERROR_PATH_NOT_FOUND). */
    AtlasPath native_dir[ATLAS_PATH];
    wcscpy(native_dir, dir);
    for (wchar_t *c = native_dir; *c; ++c) if (*c == L'/') *c = L'\\';
    int status = SHCreateDirectoryExW(NULL, native_dir, NULL);
    if (status != ERROR_SUCCESS && status != ERROR_ALREADY_EXISTS && status != ERROR_FILE_EXISTS)
        return false;
    const int n = swprintf(pending, ATLAS_PATH, L"%ls.%lu.tmp", file,
                           (unsigned long)GetCurrentProcessId());
    if (n < 0 || n >= ATLAS_PATH) return false;
    FILE *out = _wfopen(pending, L"wb");
    if (!out) return false;
#else
    if (!make_directories(dir) || !atlas_path_join(pending, dir, ".atlas-XXXXXX")) return false;
    const int fd = mkstemp(pending);
    if (fd < 0) return false;
    FILE *out = fdopen(fd, "wb");
    if (!out) {
        close(fd);
        unlink(pending);
        return false;
    }
#endif
    bool complete = fwrite(bytes, 1, size, out) == size && fflush(out) == 0;
#ifndef _WIN32
    if (complete && fsync(fileno(out)) != 0) complete = false;
#endif
    if (fclose(out) != 0) complete = false;
#ifdef _WIN32
    if (complete && MoveFileExW(pending, file, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        prune_cache(dir);
        return true;
    }
    DeleteFileW(pending);
#else
    if (complete && rename(pending, file) == 0) {
        prune_cache(dir);
        return true;
    }
    unlink(pending);
#endif
    return false;
}
