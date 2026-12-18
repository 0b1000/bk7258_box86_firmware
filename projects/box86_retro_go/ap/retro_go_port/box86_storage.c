#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "box86_storage.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <components/log.h>
#include <driver/gpio.h>
#include <os/os.h>

#include "diskio.h"
#include "ff.h"

#define TAG "retro_sd"
#define SD_CD_GPIO GPIO_6
#define SD_VOLUME "1:"
#define STORAGE_PATH_CAPACITY 512

static FATFS s_filesystem;
static beken_mutex_t s_fs_lock;
static bool s_mounted;
static unsigned int s_generation;

typedef struct {
    FIL file;
    unsigned int generation;
    bool append;
} box86_stream_t;

struct box86_dir {
    DIR directory;
    unsigned int generation;
    box86_dirent_t current;
};

static int fatfs_error(FRESULT result)
{
    switch (result) {
    case FR_NO_FILE:
    case FR_NO_PATH:
        return ENOENT;
    case FR_INVALID_NAME:
    case FR_INVALID_PARAMETER:
        return EINVAL;
    case FR_WRITE_PROTECTED:
        return EROFS;
    case FR_EXIST:
        return EEXIST;
    case FR_DENIED:
        return EACCES;
    case FR_NOT_READY:
    case FR_NOT_ENABLED:
        return ENODEV;
    case FR_NOT_ENOUGH_CORE:
        return ENOMEM;
    case FR_TOO_MANY_OPEN_FILES:
        return EMFILE;
    case FR_LOCKED:
        return EBUSY;
    default:
        return EIO;
    }
}

static int status_result(FRESULT result)
{
    if (result == FR_OK)
        return 0;
    errno = fatfs_error(result);
    return -1;
}

static bool card_inserted(void)
{
    return bk_gpio_get_input(SD_CD_GPIO) == 0;
}

static void unmount_locked(void)
{
    if (s_mounted) {
        s_mounted = false;
        ++s_generation;
        f_unmount(DISK_NUMBER_SDIO_SD, SD_VOLUME, 0);
    }
}

bool box86_storage_mount(void)
{
    // First mount is called by the Retro-Go task before opening files.
    if (s_fs_lock == NULL) {
        bk_gpio_disable_output(SD_CD_GPIO);
        bk_gpio_enable_input(SD_CD_GPIO);
        bk_gpio_pull_up(SD_CD_GPIO);
        if (rtos_init_mutex(&s_fs_lock) != BK_OK)
            return false;
    }

    rtos_lock_mutex(&s_fs_lock);
    if (!card_inserted()) {
        unmount_locked();
        rtos_unlock_mutex(&s_fs_lock);
        errno = ENODEV;
        return false;
    }
    if (!s_mounted) {
        FRESULT result = f_mount(&s_filesystem, SD_VOLUME, 1);
        if (result == FR_OK) {
            s_mounted = true;
            ++s_generation;
            BK_LOGI(TAG, "TF mounted at " BOX86_SD_ROOT "\r\n");
        } else {
            f_unmount(DISK_NUMBER_SDIO_SD, SD_VOLUME, 0);
            BK_LOGW(TAG, "TF mount failed: %d\r\n", result);
            status_result(result);
        }
    }

    bool mounted = s_mounted;
    rtos_unlock_mutex(&s_fs_lock);
    return mounted;
}

static bool lock_ready(void)
{
    if (s_fs_lock != NULL) {
        rtos_lock_mutex(&s_fs_lock);
        if (!card_inserted())
            unmount_locked();
        if (s_mounted)
            return true;
        rtos_unlock_mutex(&s_fs_lock);
    }
    errno = ENODEV;
    return false;
}

bool box86_storage_ready(void)
{
    if (!lock_ready())
        return false;
    rtos_unlock_mutex(&s_fs_lock);
    return true;
}

void box86_storage_unmount(void)
{
    if (s_fs_lock != NULL) {
        rtos_lock_mutex(&s_fs_lock);
        unmount_locked();
        rtos_unlock_mutex(&s_fs_lock);
    }
}

static bool is_sd_path(const char *path)
{
    size_t root_length = sizeof(BOX86_SD_ROOT) - 1U;
    return path != NULL && strncmp(path, BOX86_SD_ROOT, root_length) == 0 &&
           (path[root_length] == '/' || path[root_length] == '\0');
}

static bool sd_path(const char *path, char output[STORAGE_PATH_CAPACITY])
{
    if (!is_sd_path(path)) {
        errno = ENOENT;
        return false;
    }

    const char *relative = path + sizeof(BOX86_SD_ROOT) - 1U;
    if (*relative == '\0')
        relative = "/";
    if (strlen(relative) + sizeof(SD_VOLUME) > STORAGE_PATH_CAPACITY) {
        errno = ENAMETOOLONG;
        return false;
    }
    strcpy(output, SD_VOLUME);
    strcat(output, relative);
    return true;
}

static bool lock_generation(unsigned int generation)
{
    if (!lock_ready())
        return false;
    if (generation == s_generation)
        return true;
    rtos_unlock_mutex(&s_fs_lock);
    errno = ENODEV;
    return false;
}

static ssize_t stream_read(void *cookie, char *buffer, size_t length)
{
    box86_stream_t *stream = cookie;
    if (!lock_generation(stream->generation))
        return -1;

    UINT count = 0;
    FRESULT result = f_read(&stream->file, buffer, (UINT)length, &count);
    rtos_unlock_mutex(&s_fs_lock);
    return status_result(result) == 0 ? (ssize_t)count : -1;
}

static ssize_t stream_write(void *cookie, const char *buffer, size_t length)
{
    box86_stream_t *stream = cookie;
    if (!lock_generation(stream->generation))
        return -1;

    UINT count = 0;
    FRESULT result = stream->append ? f_lseek(&stream->file, f_size(&stream->file)) : FR_OK;
    if (result == FR_OK)
        result = f_write(&stream->file, buffer, (UINT)length, &count);
    rtos_unlock_mutex(&s_fs_lock);
    if (status_result(result) != 0)
        return -1;
    if (count < length)
        errno = ENOSPC;
    return (ssize_t)count;
}

#ifdef __LARGE64_FILES
typedef _off64_t cookie_offset_t;
#else
typedef off_t cookie_offset_t;
#endif

static int stream_seek(void *cookie, cookie_offset_t *offset, int origin)
{
    box86_stream_t *stream = cookie;
    if (!lock_generation(stream->generation))
        return -1;

    FSIZE_t base = 0;
    if (origin == SEEK_CUR)
        base = f_tell(&stream->file);
    else if (origin == SEEK_END)
        base = f_size(&stream->file);
    else if (origin != SEEK_SET) {
        rtos_unlock_mutex(&s_fs_lock);
        errno = EINVAL;
        return -1;
    }

    if (base > INT32_MAX || *offset < -(int64_t)base ||
        *offset > (int64_t)INT32_MAX - (int64_t)base) {
        rtos_unlock_mutex(&s_fs_lock);
        errno = EINVAL;
        return -1;
    }
    FRESULT result = f_lseek(&stream->file, (FSIZE_t)((int64_t)base + *offset));
    *offset = (cookie_offset_t)f_tell(&stream->file);
    rtos_unlock_mutex(&s_fs_lock);
    return status_result(result);
}

static int stream_close(void *cookie)
{
    box86_stream_t *stream = cookie;
    int result = -1;
    if (lock_generation(stream->generation)) {
        result = status_result(f_close(&stream->file));
        rtos_unlock_mutex(&s_fs_lock);
    }
    free(stream);
    return result;
}

FILE *box86_fopen(const char *path, const char *mode)
{
    char filename[STORAGE_PATH_CAPACITY];
    if (!sd_path(path, filename))
        return NULL;
    if (mode == NULL || (*mode != 'r' && *mode != 'w' && *mode != 'a')) {
        errno = EINVAL;
        return NULL;
    }

    bool update = strchr(mode, '+') != NULL;
    BYTE flags = (*mode == 'r' || update) ? FA_READ : 0;
    if (*mode != 'r' || update)
        flags |= FA_WRITE;
    if (*mode == 'w')
        flags |= FA_CREATE_ALWAYS;
    else if (*mode == 'a')
        flags |= FA_OPEN_APPEND;

    box86_stream_t *stream = calloc(1, sizeof(*stream));
    if (stream == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    if (!lock_ready()) {
        free(stream);
        return NULL;
    }

    FRESULT result = f_open(&stream->file, filename, flags);
    stream->append = *mode == 'a';
    stream->generation = s_generation;
    rtos_unlock_mutex(&s_fs_lock);
    if (status_result(result) != 0) {
        free(stream);
        return NULL;
    }

    const cookie_io_functions_t operations = {
        .read = (flags & FA_READ) != 0U ? stream_read : NULL,
        .write = (flags & FA_WRITE) != 0U ? stream_write : NULL,
        .seek = stream_seek,
        .close = stream_close,
    };
    FILE *file = fopencookie(stream, mode, operations);
    if (file == NULL)
        stream_close(stream);
    return file;
}

int box86_mkdir(const char *path, mode_t mode)
{
    (void)mode;
    char filename[STORAGE_PATH_CAPACITY];
    if (!sd_path(path, filename) || !lock_ready())
        return -1;
    FRESULT result = f_mkdir(filename);
    rtos_unlock_mutex(&s_fs_lock);
    return status_result(result);
}

int box86_remove(const char *path)
{
    char filename[STORAGE_PATH_CAPACITY];
    if (!sd_path(path, filename) || !lock_ready())
        return -1;
    FRESULT result = f_unlink(filename);
    rtos_unlock_mutex(&s_fs_lock);
    return status_result(result);
}

int box86_rmdir(const char *path)
{
    char filename[STORAGE_PATH_CAPACITY];
    if (!sd_path(path, filename) || !lock_ready())
        return -1;

    FILINFO info;
    FRESULT result = f_stat(filename, &info);
    if (result == FR_OK && (info.fattrib & AM_DIR) == 0) {
        rtos_unlock_mutex(&s_fs_lock);
        errno = ENOTDIR;
        return -1;
    }
    if (result == FR_OK)
        result = f_unlink(filename);
    rtos_unlock_mutex(&s_fs_lock);
    return status_result(result);
}

int box86_rename(const char *source, const char *destination)
{
    char old_filename[STORAGE_PATH_CAPACITY];
    char new_filename[STORAGE_PATH_CAPACITY];
    if (!sd_path(source, old_filename) || !sd_path(destination, new_filename) || !lock_ready())
        return -1;

    FRESULT result = f_rename(old_filename, new_filename);
    rtos_unlock_mutex(&s_fs_lock);
    return status_result(result);
}

int box86_stat(const char *path, struct stat *status)
{
    char filename[STORAGE_PATH_CAPACITY];
    if (!sd_path(path, filename) || !lock_ready())
        return -1;

    FILINFO info = {0};
    FRESULT result = FR_OK;
    if (strcmp(filename, SD_VOLUME "/") == 0)
        info.fattrib = AM_DIR;
    else
        result = f_stat(filename, &info);
    rtos_unlock_mutex(&s_fs_lock);
    if (status_result(result) != 0)
        return -1;

    memset(status, 0, sizeof(*status));
    status->st_mode = (info.fattrib & AM_DIR) != 0 ? S_IFDIR | 0777 : S_IFREG | 0666;
    status->st_size = info.fsize;
    if (info.fdate != 0) {
        struct tm date = {
            .tm_year = (info.fdate >> 9) + 80,
            .tm_mon = ((info.fdate >> 5) & 15) - 1,
            .tm_mday = info.fdate & 31,
            .tm_hour = info.ftime >> 11,
            .tm_min = (info.ftime >> 5) & 63,
            .tm_sec = (info.ftime & 31) * 2,
            .tm_isdst = -1,
        };
        status->st_mtime = mktime(&date);
    }
    return 0;
}

box86_dir_t *box86_opendir(const char *path)
{
    char filename[STORAGE_PATH_CAPACITY];
    if (!sd_path(path, filename))
        return NULL;

    box86_dir_t *directory = calloc(1, sizeof(*directory));
    if (directory == NULL) {
        errno = ENOMEM;
        return NULL;
    }
    if (!lock_ready()) {
        free(directory);
        return NULL;
    }

    FRESULT result = f_opendir(&directory->directory, filename);
    directory->generation = s_generation;
    rtos_unlock_mutex(&s_fs_lock);
    if (status_result(result) != 0) {
        free(directory);
        return NULL;
    }
    return directory;
}

const box86_dirent_t *box86_readdir(box86_dir_t *directory)
{
    if (!lock_generation(directory->generation))
        return NULL;

    FILINFO info;
    FRESULT result = f_readdir(&directory->directory, &info);
    rtos_unlock_mutex(&s_fs_lock);
    if (status_result(result) != 0 || info.fname[0] == '\0')
        return NULL;

    snprintf(directory->current.d_name, sizeof(directory->current.d_name), "%s", info.fname);
    directory->current.d_type = (info.fattrib & AM_DIR) != 0 ? BOX86_DT_DIR : BOX86_DT_REG;
    return &directory->current;
}

int box86_closedir(box86_dir_t *directory)
{
    int result = -1;
    if (lock_generation(directory->generation)) {
        result = status_result(f_closedir(&directory->directory));
        rtos_unlock_mutex(&s_fs_lock);
    }
    free(directory);
    return result;
}

// File access inside the emulator cores also goes through these linker hooks.
// SDK users of Newlib outside the TF mount keep their original operations.
FILE *__real_fopen(const char *path, const char *mode);
int __real_remove(const char *path);
int __real_rename(const char *source, const char *destination);
int __real_mkdir(const char *path, mode_t mode) __attribute__((weak));
int __real_rmdir(const char *path) __attribute__((weak));
int __real_stat(const char *path, struct stat *status);

FILE *__wrap_fopen(const char *path, const char *mode)
{
    return is_sd_path(path) ? box86_fopen(path, mode) : __real_fopen(path, mode);
}

int __wrap_remove(const char *path)
{
    return is_sd_path(path) ? box86_remove(path) : __real_remove(path);
}

int __wrap_rename(const char *source, const char *destination)
{
    bool source_sd = is_sd_path(source);
    bool destination_sd = is_sd_path(destination);
    if (source_sd != destination_sd) {
        errno = EXDEV;
        return -1;
    }
    return source_sd ? box86_rename(source, destination) : __real_rename(source, destination);
}

int __wrap_mkdir(const char *path, mode_t mode)
{
    if (is_sd_path(path))
        return box86_mkdir(path, mode);
    if (__real_mkdir != NULL)
        return __real_mkdir(path, mode);
    errno = ENOSYS;
    return -1;
}

int __wrap_rmdir(const char *path)
{
    if (is_sd_path(path))
        return box86_rmdir(path);
    if (__real_rmdir != NULL)
        return __real_rmdir(path);
    errno = ENOSYS;
    return -1;
}

int __wrap_stat(const char *path, struct stat *status)
{
    return is_sd_path(path) ? box86_stat(path, status) : __real_stat(path, status);
}
