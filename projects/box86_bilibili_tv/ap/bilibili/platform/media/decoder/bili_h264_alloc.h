#ifndef BILI_H264_ALLOC_H
#define BILI_H264_ALLOC_H

#ifdef BILI_H264_HOST_TEST
#include <stdlib.h>
#define bili_h264_alloc malloc
#define bili_h264_free free
#else
#include <os/mem.h>
#define bili_h264_alloc(size) psram_malloc(size)
#define bili_h264_free(ptr) psram_free(ptr)
#endif

#endif
