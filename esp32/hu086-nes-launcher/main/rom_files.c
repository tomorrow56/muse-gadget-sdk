#include "rom_files.h"
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

FILE *hu086_nes_fopen(const char *path, const char *mode)
{
    if (!path || !mode || strncmp(path, "/sdcard/", 8) ||
        (strcmp(mode, "r") && strcmp(mode, "rb"))) {
        errno = EROFS;
        return NULL;
    }
    return fopen(path, mode);
}

bool hu086_rom_filename(const char *name)
{
    if (!name || name[0] == '.' || strchr(name, '/') || strchr(name, '\\')) return false;
    size_t length = strlen(name);
    return length > 4 && length < HU086_ROM_NAME_MAX && !strcasecmp(name + length - 4, ".nes");
}

static int compare(const void *a, const void *b)
{
    return strcasecmp(((const hu086_rom_entry_t *)a)->name, ((const hu086_rom_entry_t *)b)->name);
}

int hu086_rom_list(const char *directory, hu086_rom_entry_t *entries, size_t capacity, bool *truncated)
{
    if (!directory || !entries || !capacity || !truncated) return -1;
    *truncated = false;
    DIR *dir = opendir(directory);
    if (!dir) return -1;
    size_t count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!hu086_rom_filename(entry->d_name)) continue;
        char path[512];
        int n = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
        struct stat info;
        if (n < 0 || (size_t)n >= sizeof(path) || stat(path, &info) || !S_ISREG(info.st_mode)) continue;
        if (count == capacity) {
            *truncated = true;
            continue;
        }
        memcpy(entries[count++].name, entry->d_name, strlen(entry->d_name) + 1);
    }
    closedir(dir);
    qsort(entries, count, sizeof(*entries), compare);
    return (int)count;
}

bool hu086_rom_valid(const char *path)
{
    struct stat info;
    if (!path || stat(path, &info) || !S_ISREG(info.st_mode) || info.st_size < 16 ||
        info.st_size > HU086_ROM_MAX_BYTES) return false;
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    uint8_t header[16];
    bool read_ok = fread(header, 1, sizeof(header), file) == sizeof(header);
    fclose(file);
    if (!read_ok || memcmp(header, "NES\x1a", 4) || !header[4] || (header[7] & 0x0f)) return false;
    size_t required = 16u + (header[6] & 4 ? 512u : 0u) + (size_t)header[4] * 16384u + (size_t)header[5] * 8192u;
    return (uint64_t)info.st_size >= required;
}
