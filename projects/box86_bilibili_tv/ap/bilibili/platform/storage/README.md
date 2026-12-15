# BK SD cover cache

This module stores downloaded JPEG covers under `/sd0/bilibili/` using the BK SDK VFS and FATFS
mount APIs. It does not perform networking and does not call LVGL. The caller passes
`bili_cover_store_body_cb` to `bili_http_bk_get`, then calls `commit` only after the HTTP transport
reports a complete response; every HTTP, callback, or validation failure must call `abort`.

## API lifecycle

1. Call `bili_cover_store_init()` after `bk_init()`. It mounts the SDK SD device at `/sd0` and
   creates `/sd0/bilibili`. A missing card returns `-ENODEV`; callers can continue
   without covers and retry initialization on a later request.
2. Call `bili_cover_store_lookup(bvid, path, size)`. A valid cache hit returns the POSIX path
   `/sd0/bilibili/<BVID>.jpg`; a miss returns `-ENOENT`. The SDK FatFS `stat` adapter returns raw
   `FRESULT` values and may not set `errno`, so `lookup` cannot distinguish a missing file from a
   `stat` I/O error and treats either as a cache miss. The write path reports an error if the
   volume cannot then be read or written.
3. On a miss, keep one `bili_cover_store_writer` alive for the entire request and call
   `bili_cover_store_begin()`. The writer must not be copied or used by another task.
4. Stream response bytes through `bili_cover_store_body_cb(&writer, data, length)`. It writes
   synchronously to a temporary file capped at 256 KiB.
5. After a complete 2xx HTTP response, call `bili_cover_store_commit()`. It checks JPEG SOI/EOI
   markers, flushes and closes the temporary file, and evicts the oldest unpinned covers as needed
   before renaming `.BVID.part` to `BVID.jpg`. The committed cache is capped at 4 MiB. If too little
   space can be reclaimed, `commit` returns `-ENOSPC`. On any other path call
   `bili_cover_store_abort()` to remove the partial file.
6. Pin a cache hit before publishing the image source to LVGL. Release its pin after LVGL replaces
   or deletes that source. The storage worker serializes lookup with the next cache mutation.

BVID names are accepted only in the `BV` plus ten ASCII alphanumeric form. Arbitrary URLs or paths
are never used as file names. The single-writer state is global and expects calls to be serialized
by the application network worker. The in-memory pin table is protected by a mutex. Cache files
without recent access records are ordered by their FATFS modification time.

## SDK assumptions and follow-up

The current AP config enables `CONFIG_VFS`, `CONFIG_FATFS`, `CONFIG_FATFS_SDCARD`, and
`CONFIG_SDCARD`. The mount fields follow `components/bk_audio/audio_streams/vfs_stream/`:
`FATFS_DEVICE`, `FATFS_DEV_SDCARD`, target `VFS_SD_0_PATITION_0` (`/sd0`), filesystem `fatfs`.
`bk_posix.h` maps the POSIX-shaped calls to BK VFS (`open`, `write`, `fsync`, `rename`, `stat`,
`mkdir`, and directory iteration). Both temporary and final files stay in the same directory so
the FATFS rename is expected to be atomic at the filesystem level.

The BK VFS wrapper does not consistently use POSIX return values: FatFS `mkdir`, `stat`, `unlink`,
`rename`, `fsync`, and `close` return zero on success and may return positive FatFS errors. The
adapter checks zero explicitly; `stat` errors are mapped to cache misses because the SDK layer does
not expose a reliable `errno` mapping for `FR_NO_FILE` versus I/O errors.

The Wi-Fi credential store shares the `/sd0` mount and writes a separate configuration record in
the card root. The cover cache only evicts valid cover filenames under `/sd0/bilibili/`.
