#pragma once

#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>

#define BOX86_SD_ROOT "/sd"
#define BOX86_DT_DIR 4
#define BOX86_DT_REG 8

typedef struct box86_dir box86_dir_t;
typedef struct {
    unsigned char d_type;
    char d_name[256];
} box86_dirent_t;

bool box86_storage_mount(void);
bool box86_storage_ready(void);
void box86_storage_unmount(void);

FILE *box86_fopen(const char *path, const char *mode);
int box86_mkdir(const char *path, mode_t mode);
int box86_remove(const char *path);
int box86_rename(const char *source, const char *destination);
int box86_rmdir(const char *path);
int box86_stat(const char *path, struct stat *status);

box86_dir_t *box86_opendir(const char *path);
const box86_dirent_t *box86_readdir(box86_dir_t *directory);
int box86_closedir(box86_dir_t *directory);
