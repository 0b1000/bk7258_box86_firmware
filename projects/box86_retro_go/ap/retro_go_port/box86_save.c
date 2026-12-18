#include "box86_save.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "config.h"

static bool save_suffix(char *output, size_t capacity, const char *path, const char *suffix)
{
    int length = snprintf(output, capacity, "%s%s", path, suffix);
    if (length < 0 || (size_t)length >= capacity) {
        errno = ENAMETOOLONG;
        return false;
    }
    return true;
}

/* Returns 1 for a regular file, 0 for an absent file, -1 for errors. */
static int save_file_status(const char *path)
{
    struct stat info;
    if (stat(path, &info) != 0)
        return errno == ENOENT ? 0 : -1;
    if (!S_ISREG(info.st_mode)) {
        errno = EINVAL;
        return -1;
    }
    return 1;
}

const char *box86_save_path(const char *path, char *backup, size_t capacity)
{
    if (save_file_status(path) == 0 && save_suffix(backup, capacity, path, ".bak") &&
        save_file_status(backup) == 1)
        return backup;
    return path;
}

bool box86_save_replace(const char *path, box86_save_writer_t *write_file, void *context)
{
    char temporary[RG_PATH_MAX + sizeof(".new")];
    char backup[RG_PATH_MAX + sizeof(".bak")];
    if (!save_suffix(temporary, sizeof(temporary), path, ".new") ||
        !save_suffix(backup, sizeof(backup), path, ".bak"))
        return false;

    int current = save_file_status(path);
    int previous = save_file_status(backup);
    if (current < 0 || previous < 0 || save_file_status(temporary) < 0)
        return false;

    int error;
    if (!write_file(temporary, context))
        goto fail;
    if (current && ((previous && remove(backup) != 0) || rename(path, backup) != 0))
        goto fail;

    if (rename(temporary, path) == 0) {
        remove(backup);
        return true;
    }

    if (current) {
        int error = errno;
        /* If restoration fails, readers can still find the backup. */
        rename(backup, path);
        errno = error;
    }

fail:
    error = errno;
    remove(temporary);
    errno = error;
    return false;
}

bool box86_save_delete(const char *path)
{
    char backup[RG_PATH_MAX + sizeof(".bak")];
    if (!save_suffix(backup, sizeof(backup), path, ".bak"))
        return false;
    if (remove(backup) != 0 && errno != ENOENT)
        return false;
    return remove(path) == 0 || errno == ENOENT;
}
