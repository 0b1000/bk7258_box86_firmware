#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef bool box86_save_writer_t(const char *temporary_path, void *context);

/* The writer must close the file and report write and close failures. */
bool box86_save_replace(const char *path, box86_save_writer_t *write_file, void *context);

/* The caller supplies room for the path and the ".bak" suffix. */
const char *box86_save_path(const char *path, char *backup, size_t capacity);

/* Remove the backup before the primary so deleted saves cannot reappear. */
bool box86_save_delete(const char *path);
