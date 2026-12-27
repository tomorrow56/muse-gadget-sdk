#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#define HU086_ROM_NAME_MAX 256
#define HU086_ROM_MAX_BYTES (2u * 1024u * 1024u)

typedef struct {
    char name[HU086_ROM_NAME_MAX];
} hu086_rom_entry_t;

FILE *hu086_nes_fopen(const char *path, const char *mode);
bool hu086_rom_filename(const char *name);
int hu086_rom_list(const char *directory, hu086_rom_entry_t *entries, size_t capacity, bool *truncated);
bool hu086_rom_valid(const char *path);
