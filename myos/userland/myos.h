/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef MYOS_H
#define MYOS_H

/* Mark this as a MyOS-targeted build (not real Windows) so gui.h
   provides its own Win32 type definitions even under MinGW. */
#define __MYOS_TARGET__

#include <stdint.h>

__declspec(dllimport) void     myos_print(const char *str);
__declspec(dllimport) void     myos_putchar(char c);
__declspec(dllimport) void     myos_clear(void);
__declspec(dllimport) void     myos_set_color(uint8_t color);
__declspec(dllimport) char     myos_getkey(void);
__declspec(dllimport) int      myos_haskey(void);

typedef struct {
    uint8_t  scancode;
    uint8_t  pressed;
    uint8_t  extended;
    uint8_t  reserved;
    uint32_t timestamp;
} myos_key_event_t;

__declspec(dllimport) int      myos_get_key_event(myos_key_event_t *ev);
__declspec(dllimport) int      myos_has_key_event(void);
__declspec(dllimport) int      myos_reset_key_state(void);

__declspec(dllimport) void    *myos_alloc(uint32_t size);
__declspec(dllimport) void     myos_free(void *ptr);
__declspec(dllimport) int      myos_read_file(const char *path, uint8_t *buf, uint32_t max);
__declspec(dllimport) void     myos_exit(int code);
__declspec(dllimport) uint32_t myos_uptime(void);

__declspec(dllimport) int         myos_write_file(const char *path, const uint8_t *data, uint32_t size);
__declspec(dllimport) int         myos_delete(const char *path);
__declspec(dllimport) int         myos_mkdir(const char *path);
__declspec(dllimport) int         myos_rmdir(const char *path);
__declspec(dllimport) int         myos_rename(const char *src, const char *dst);
__declspec(dllimport) int         myos_link(const char *src, const char *dst);
__declspec(dllimport) int         myos_list_dir(const char *path, char *buf, uint32_t max);
__declspec(dllimport) int         myos_chdir(const char *path);
__declspec(dllimport) const char *myos_getcwd(void);
__declspec(dllimport) void        myos_sleep(uint32_t ticks);
__declspec(dllimport) void        myos_get_time(uint8_t *h, uint8_t *m, uint8_t *s);

/* Handle-based file I/O */
#define FMODE_READ      0
#define FMODE_WRITE     1
#define FMODE_APPEND    2
#define FMODE_READWRITE 3
#define FMODE_NOFOLLOW  0x40    /* together with one of them: the symbolic link itself when the path ends in one */
#define FSEEK_SET    0
#define FSEEK_CUR    1
#define FSEEK_END    2

__declspec(dllimport) int         myos_fopen(const char *path, uint8_t mode);
__declspec(dllimport) int         myos_fcreate(const char *path);
__declspec(dllimport) int         myos_fclose(int fd);
__declspec(dllimport) int         myos_fread(int fd, uint8_t *buf, uint32_t count);
__declspec(dllimport) int         myos_fwrite(int fd, const uint8_t *data, uint32_t count);
__declspec(dllimport) int         myos_fseek(int fd, int32_t offset, int origin);
__declspec(dllimport) int         myos_ftell(int fd);
__declspec(dllimport) int         myos_feof(int fd);

typedef struct {
    uint8_t  attrib;
    uint8_t  size_hi;          /* bits 32..39 of the size (was padding; NTFS files > 4 GB) */
    uint32_t file_size;
    uint32_t first_cluster;
    uint32_t volume_serial;
    uint32_t nlink;
    uint16_t mtime, mdate;
    uint16_t ctime, cdate;
    uint16_t adate;
} myos_file_info_t;

__declspec(dllimport) int         myos_file_info(const char *path, myos_file_info_t *info);

/* myos_path_stat (0, -1 = no such name, -2 = a folder on the way or the drive is not there): what myos_get_attrib, myos_file_info and myos_file_times_get answer, with one walk
 * of the path (0 = found, -1 = not found).  flags bit 0: t[] holds the exact NTFS times (creation,
 * last write, change, last access; 100 ns since 1601).  A drive root: attrib 0x10, nothing else. */
typedef struct {
    myos_file_info_t fi;
    uint32_t flags;
    uint32_t fs_type;           /* 1 FAT32, 2 NTFS, 3 exFAT */
    uint64_t t[4];
} myos_path_stat_t;
__declspec(dllimport) int         myos_path_stat(const char *path, myos_path_stat_t *st);
/* flags bits 16..31 (NTFS): the sequence number of the file's record.  A file's number on Windows = first_cluster | sequence << 48; this finds the file
 * again: its paths, NUL-terminated, an empty one behind the last.  Returns how many names it has (more than written when cap is too small),
 * -1 no such file, -2 the volume has no such numbers, -3 not allowed. */
__declspec(dllimport) int         myos_paths_by_id(char letter, uint64_t id, char *buf, uint32_t cap);
/* Files with holes (NTFS): parts nobody has written read as zeros and take no room on the disk.  SET: the open file may have holes from now on; CLEAR: not any more
 * (its holes get room); ZERO: [io[0], io[1]) reads as zeros, whole units of 64 KB in there become holes; RANGES: the parts of io[0], io[1] bytes long that have
 * room, pairs of offset and length in out, returns how many there are (maybe more than fit); ROOM: out[0] = the bytes the file takes on the disk, returns its kind
 * (bit 0 may have holes - attribute 0x80 in myos_get_attrib -, bit 1 compressed); ANEW: the file is made anew: empty, a normal one, without named streams.  -1 = failed (myos_get_last_error), -2 = not on this kind of volume. */
#define MYOS_SPARSE_SET    1
#define MYOS_SPARSE_CLEAR  2
#define MYOS_SPARSE_ZERO   3
#define MYOS_SPARSE_RANGES 4
#define MYOS_SPARSE_ROOM   5
#define MYOS_SPARSE_ANEW   6
/* The times of a file the program wants left alone by its own work (io[0]: bit 0 the last write, bit 1 the last change): for all that is done through the open
 * file fd, or with fd -1 for what this thread does by name (rename, attributes, access list ...) until it says 0. */
#define MYOS_FILE_HOLD_TIMES 7
/* The attributes of a path, Windows' numbers (SetFileAttributes): exactly those of io[0] from now on, as far as the volume can keep them.  fd -1, out = the
 * path (UTF-8), cap = its length.  -2: a folder cannot have one of them (temporary).  What a path has: myos_path_stat, flags bits 8..15 - from the
 * lowest: temporary, offline, not indexed, no scrub, pinned, unpinned, compressed, encrypted. */
#define MYOS_FILE_SET_ATTRS  8
__declspec(dllimport) int         myos_file_ctl(int fd, int op, const uint64_t io[2], uint64_t *out, uint32_t cap);
__declspec(dllimport) uint32_t    myos_tasks_ended(void);   /* counts processes and threads that have ended: while it stands still nobody who was alive is gone */
__declspec(dllimport) int         myos_crash_note(uint32_t code, uint64_t addr);   /* this program ends because of that exception: the desktop tells the user */
/* myos_dir_stat: a folder's entries with their myos_path_stat data, one walk.  Records: uint16 record
 * length, uint16 name length, 4 pad, myos_path_stat_t, the name (UTF-8) + NUL; 8-byte aligned.
 * Returns the bytes written, or 0x40000000 | the size needed when cap is too small; -1 = no folder. */
#define MYOS_DIRSTAT_HDR 8
/* only: NULL = every entry, else just the entries named `only` (ASCII case-insensitive) */
__declspec(dllimport) int         myos_dir_stat(const char *path, void *buf, uint32_t cap, const char *only);
__declspec(dllimport) void       *myos_realloc(void *ptr, uint32_t new_size);

/* System registry backend (UTF-16 string lengths are bytes, excluding NUL) */
typedef struct {
    int root_id;
    const uint16_t *path;
    uint32_t path_len;
    uint32_t create;
    int *key_id;
    uint32_t *disposition;
} myos_reg_open_req_t;

typedef struct {
    int key_id;
    uint32_t info_class;
    void *buffer;
    uint32_t length;
    uint32_t *result_length;
} myos_reg_query_key_req_t;

typedef struct {
    int key_id;
    uint32_t info_class;
    const void *buffer;
    uint32_t length;
} myos_reg_set_key_info_req_t;

typedef struct {
    int key_id;
    const uint16_t *name;
    uint32_t name_len;
    uint32_t type;
    const void *data;
    uint32_t data_len;
} myos_reg_set_value_req_t;

typedef struct {
    int key_id;
    const uint16_t *name;
    uint32_t name_len;
    uint32_t info_class;
    void *buffer;
    uint32_t length;
    uint32_t *result_length;
} myos_reg_query_value_req_t;

typedef struct {
    int key_id;
    const uint16_t *name;
    uint32_t name_len;
} myos_reg_delete_value_req_t;

typedef struct {
    int key_id;
    uint32_t index;
    uint32_t info_class;
    void *buffer;
    uint32_t length;
    uint32_t *result_length;
} myos_reg_enum_key_req_t;

typedef struct {
    int key_id;
    uint32_t index;
    uint32_t info_class;
    void *buffer;
    uint32_t length;
    uint32_t *result_length;
} myos_reg_enum_value_req_t;

typedef struct {
    int key_id;
    uint16_t *buffer;
    uint32_t length;
    uint32_t *result_length;
} myos_reg_path_req_t;

typedef struct {
    int key_id;
    const uint16_t *new_name;
    uint32_t new_name_len;
} myos_reg_rename_req_t;

typedef struct {
    int op;                     /* 0 watch, 1 end the watches of this cookie */
    int key_id;
    uint32_t filter;            /* REG_NOTIFY_CHANGE_*; bit 31: the keys below it too */
    uint32_t cookie;            /* the program's handle of the key */
    int event;                  /* an event handle; with flag 1 the number of an event of the caller */
    uint32_t flags;
} myos_reg_watch_req_t;

typedef struct {
    int key_id;
    int fd;
} myos_reg_fd_req_t;

typedef struct {
    int root_id;
    const uint16_t *path;
    uint32_t path_len;
    const char *source_path;
    int *key_id;
} myos_reg_load_path_req_t;

typedef struct {
    int root_id;
    const uint16_t *path;
    uint32_t path_len;
} myos_reg_unload_req_t;

typedef struct {
    int key_id;
    const char *new_path;
    const char *old_path;
} myos_reg_replace_path_req_t;

__declspec(dllimport) int         myos_reg_open(myos_reg_open_req_t *req);
__declspec(dllimport) int         myos_reg_close(int key_id);
__declspec(dllimport) int         myos_reg_query_key(myos_reg_query_key_req_t *req);
__declspec(dllimport) int         myos_reg_set_key_info(myos_reg_set_key_info_req_t *req);
__declspec(dllimport) int         myos_reg_set_value(myos_reg_set_value_req_t *req);
__declspec(dllimport) int         myos_reg_query_value(myos_reg_query_value_req_t *req);
__declspec(dllimport) int         myos_reg_delete_key(int key_id);
__declspec(dllimport) int         myos_reg_delete_value(myos_reg_delete_value_req_t *req);
__declspec(dllimport) int         myos_reg_enum_key(myos_reg_enum_key_req_t *req);
__declspec(dllimport) int         myos_reg_enum_value(myos_reg_enum_value_req_t *req);
__declspec(dllimport) int         myos_reg_flush(int key_id);
__declspec(dllimport) int         myos_reg_get_path(myos_reg_path_req_t *req);
__declspec(dllimport) int         myos_reg_rename(myos_reg_rename_req_t *req);
__declspec(dllimport) int         myos_reg_watch(myos_reg_watch_req_t *req);     /* tell me when a key changes, whoever changes it (one shot) */
__declspec(dllimport) int         myos_reg_save_fd(myos_reg_fd_req_t *req);
__declspec(dllimport) int         myos_reg_restore_fd(myos_reg_fd_req_t *req);
__declspec(dllimport) int         myos_reg_load_path(myos_reg_load_path_req_t *req);
__declspec(dllimport) int         myos_reg_unload(myos_reg_unload_req_t *req);
__declspec(dllimport) int         myos_reg_replace_path(myos_reg_replace_path_req_t *req);

/* Shared NLS backend for Wine ntdll */
#define MYOS_NLS_TYPE_LOCALE   0u
#define MYOS_NLS_TYPE_SORTKEYS 9u
#define MYOS_NLS_TYPE_CASEMAP  10u
#define MYOS_NLS_TYPE_CODEPAGE 11u

typedef struct {
    uint32_t type;
    uint32_t id;
    void **section_ptr;
    uint64_t *section_size;
    uint32_t *lcid;
} myos_nls_section_req_t;

__declspec(dllimport) int         myos_nls_get_section(myos_nls_section_req_t *req);

/* Shared Unicode/codepage backend outside NLS file sections */
#define MYOS_UNICODE_OP_MB_TO_WC        1u
#define MYOS_UNICODE_OP_WC_TO_MB        2u
#define MYOS_UNICODE_OP_UPCASE_WC_TO_MB 3u

#define MYOS_UNICODE_CP_ACP             0u
#define MYOS_UNICODE_CP_OEM             1u
#define MYOS_UNICODE_CP_UTF8            65001u
#define MYOS_UNICODE_CP_1252            1252u
#define MYOS_UNICODE_CP_437             437u

#define MYOS_UNICODE_COMPARE_IGNORECASE 1u

typedef struct {
    uint32_t op;
    uint32_t codepage;
    const void *src;
    uint32_t src_len;
    void *dst;
    uint32_t dst_len;
    uint32_t *result_len;
} myos_unicode_convert_req_t;

typedef struct {
    const uint16_t *left;
    uint32_t left_len;
    const uint16_t *right;
    uint32_t right_len;
    uint32_t flags;
    int32_t *result;
} myos_unicode_compare_req_t;

__declspec(dllimport) int         myos_unicode_convert(myos_unicode_convert_req_t *req);
__declspec(dllimport) int         myos_unicode_compare(myos_unicode_compare_req_t *req);

/* Shared icon/cursor/resource lookup cache */
#define MYOS_RESCACHE_KIND_CURSOR   1u
#define MYOS_RESCACHE_KIND_ICON     2u
#define MYOS_RESCACHE_KIND_RESOURCE 3u

#define MYOS_RESCACHE_FLAG_SHARED      0x00000001u
#define MYOS_RESCACHE_FLAG_TYPE_STRING 0x00000002u
#define MYOS_RESCACHE_FLAG_NAME_STRING 0x00000004u
#define MYOS_RESCACHE_FLAG_WANT_DIR    0x00010000u
#define MYOS_RESCACHE_FLAG_LEVEL_SHIFT 24

#define MYOS_RESCACHE_ICON_HANDLE_BASE 0x20000000ULL

typedef struct {
    uint32_t kind;
    uint32_t flags;
    uint64_t module_key;
    uint64_t type_key;
    uint64_t name_key;
    uint32_t language;
    uint32_t width;
    uint32_t height;
} myos_rescache_key_t;

typedef struct {
    myos_rescache_key_t key;
    uint64_t handle;
    uint32_t rva;
    uint32_t size;
    uint32_t codepage;
    uint32_t data;
    uint32_t value0;
    uint32_t value1;
} myos_rescache_entry_t;

typedef struct {
    const myos_rescache_key_t *key;
    myos_rescache_entry_t *entry;
} myos_rescache_lookup_req_t;

typedef struct {
    const myos_rescache_entry_t *entry;
} myos_rescache_store_req_t;

__declspec(dllimport) int         myos_rescache_lookup(myos_rescache_lookup_req_t *req);
__declspec(dllimport) int         myos_rescache_store(myos_rescache_store_req_t *req);

/* Shared font backend for native GUI and Wine win32u */
#define MYOS_FONT_MAX_PATH 260u
#define MYOS_FONT_FLAG_BITMAP 1u

typedef struct {
    const char *path;
    void **section_ptr;
    uint64_t *section_size;
} myos_font_section_req_t;

typedef struct {
    uint32_t index;
    char *path;
    uint32_t path_capacity;
    uint64_t *file_size;
    uint32_t *flags;
} myos_font_enum_req_t;

__declspec(dllimport) int         myos_font_get_section(myos_font_section_req_t *req);
__declspec(dllimport) int         myos_font_enum(myos_font_enum_req_t *req);

/* Shared SxS backend for Wine ntdll */
#define MYOS_SXS_MAX_PATH          512u
#define MYOS_SXS_MAX_FIELD         128u
#define MYOS_SXS_MANIFEST_MAX_SIZE (1024u * 1024u)

typedef struct {
    const char *path;
    void *buffer;
    uint32_t buffer_size;
    uint32_t *size;
} myos_sxs_manifest_req_t;

typedef struct {
    const char *name;
    const char *arch;
    const char *public_key;
    const char *language;
    const char *type;
    uint16_t version_major;
    uint16_t version_minor;
    uint16_t version_build;
    uint16_t version_revision;
    uint16_t selected_major;
    uint16_t selected_minor;
    uint16_t selected_build;
    uint16_t selected_revision;
    char *manifest_path;
    uint32_t manifest_path_size;
    char *assembly_dir;
    uint32_t assembly_dir_size;
} myos_sxs_assembly_req_t;

__declspec(dllimport) int         myos_sxs_get_manifest(myos_sxs_manifest_req_t *req);
__declspec(dllimport) int         myos_sxs_lookup_assembly(myos_sxs_assembly_req_t *req);
__declspec(dllimport) int         myos_sxs_store_assembly(myos_sxs_assembly_req_t *req);

/* Version number (major.minor.patch packed as 0x00MMNNPP) */
__declspec(dllimport) extern uint32_t myos_version;

/* Error codes */
#define MYOS_ERR_NONE           0
#define MYOS_ERR_FILE_NOT_FOUND 1
#define MYOS_ERR_ACCESS_DENIED  2
#define MYOS_ERR_INVALID_HANDLE 3
#define MYOS_ERR_DISK_FULL      4
#define MYOS_ERR_ALREADY_EXISTS 5
#define MYOS_ERR_NOT_EMPTY      6
#define MYOS_ERR_OUT_OF_MEMORY  7
#define MYOS_ERR_INVALID_PARAM  8
#define MYOS_ERR_EOF            9
#define MYOS_ERR_IO_ERROR       10

__declspec(dllimport) int         myos_get_last_error(void);
__declspec(dllimport) const char *myos_error_string(int err);
__declspec(dllimport) void        myos_set_last_error(int err);
__declspec(dllimport) int         myos_disk_info(uint32_t *total, uint32_t *free_bytes, uint32_t *cluster_size);
__declspec(dllimport) int         myos_readline(char *buf, uint32_t max_len);

/* Wildcard file search */
typedef struct {
    char     name[256];
    uint32_t size;
    uint8_t  attrib;
    uint8_t  size_hi;      /* bits 32..39 of the size (was padding; NTFS files > 4 GB) */
    uint16_t mtime;
    uint16_t mdate;
} myos_find_data_t;

__declspec(dllimport) int         myos_find_first(const char *pattern, myos_find_data_t *data);
__declspec(dllimport) int         myos_find_next(int ctx, myos_find_data_t *data);
__declspec(dllimport) int         myos_find_close(int ctx);

/* File attributes and timestamps */
__declspec(dllimport) int         myos_get_attrib(const char *path, uint8_t *attrib);
__declspec(dllimport) int         myos_set_attrib(const char *path, uint8_t attrib);
__declspec(dllimport) int         myos_get_filetime(const char *path, uint16_t *mtime, uint16_t *mdate);
__declspec(dllimport) int         myos_set_filetime(const char *path, uint16_t mtime, uint16_t mdate);

/* Environment variables */
__declspec(dllimport) const char *myos_getenv(const char *key);
__declspec(dllimport) int         myos_setenv(const char *key, const char *value);

/* String utilities */
__declspec(dllimport) uint32_t    myos_strlen(const char *s);
__declspec(dllimport) int         myos_strcmp(const char *a, const char *b);
__declspec(dllimport) char       *myos_strcpy(char *dst, const char *src);
__declspec(dllimport) char       *myos_strncpy(char *dst, const char *src, uint32_t n);
__declspec(dllimport) void       *myos_memcpy(void *dst, const void *src, uint32_t n);
__declspec(dllimport) void       *myos_memset(void *dst, int val, uint32_t n);

/* ========== GUI API ========== */

/* Graphics primitives */
__declspec(dllimport) void     myos_gfx_pixel(int x, int y, uint32_t color);
__declspec(dllimport) uint32_t myos_gfx_get_pixel(int x, int y);
__declspec(dllimport) void     myos_gfx_line(int x1, int y1, int x2, int y2, uint32_t color);
__declspec(dllimport) void     myos_gfx_hline(int x, int y, int w, uint32_t color);
__declspec(dllimport) void     myos_gfx_vline(int x, int y, int h, uint32_t color);
__declspec(dllimport) void     myos_gfx_rect(int x, int y, int w, int h, uint32_t color);
__declspec(dllimport) void     myos_gfx_fill_rect(int x, int y, int w, int h, uint32_t color);
__declspec(dllimport) void     myos_gfx_circle(int cx, int cy, int r, uint32_t color);
__declspec(dllimport) void     myos_gfx_fill_circle(int cx, int cy, int r, uint32_t color);
__declspec(dllimport) void     myos_gfx_clear(uint32_t color);
__declspec(dllimport) void     myos_gfx_flip(void);
__declspec(dllimport) int      myos_gfx_present_rect(int x, int y, int w, int h);
__declspec(dllimport) uint32_t myos_gfx_width(void);
__declspec(dllimport) uint32_t myos_gfx_height(void);
__declspec(dllimport) void     myos_gfx_set_clip(int x, int y, int w, int h);
__declspec(dllimport) void     myos_gfx_reset_clip(void);

/* Text rendering */
typedef struct { uint8_t w, h, first, last; const uint8_t *data; } myos_font_t;
__declspec(dllimport) void     myos_gfx_text(int x, int y, const char *str,
                                              uint32_t fg, uint32_t bg,
                                              const myos_font_t *font);
__declspec(dllimport) void     myos_gfx_text_buf(uint32_t *pixels, int bmp_w, int bmp_h,
                                                  int x, int y, const char *str,
                                                  uint32_t fg, uint32_t bg,
                                                  const myos_font_t *font);
__declspec(dllimport) int      myos_gfx_text_width(const char *str, const myos_font_t *font);

/* Color macros */
#define MYOS_RGB(r, g, b)  ((uint32_t)(((r)<<16) | ((g)<<8) | (b)))
#define MYOS_BLACK          MYOS_RGB(0, 0, 0)
#define MYOS_WHITE          MYOS_RGB(255, 255, 255)
#define MYOS_RED            MYOS_RGB(255, 0, 0)
#define MYOS_GREEN          MYOS_RGB(0, 255, 0)
#define MYOS_BLUE           MYOS_RGB(0, 0, 255)
#define MYOS_LIGHT_GRAY     MYOS_RGB(192, 192, 192)
#define MYOS_DARK_GRAY      MYOS_RGB(128, 128, 128)
#define MYOS_YELLOW         MYOS_RGB(255, 255, 0)
#define MYOS_TRANSPARENT    0xFFFFFFFF

/* ========== Networking API ========== */

#define MYOS_SOCK_TCP  1
#define MYOS_SOCK_UDP  2

typedef struct {
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns;
    uint8_t  mac[6];
    uint8_t  flags;      /* MYOS_NET_CONFIGURED | MYOS_NET_FLAGS_VALID */
    uint8_t  pad;
} myos_net_config_t;
#define MYOS_NET_CONFIGURED  0x01     /* the address is usable (0 while a WLAN link is down or DHCP runs) */
#define MYOS_NET_WIRED       0x02     /* the traffic goes through a cable, also when a WLAN is connected beside it */
#define MYOS_NET_NO_INTERNET 0x04     /* connected, but nothing out there answers: no name server, no connection */
#define MYOS_NET_FLAGS_VALID 0x80     /* the kernel fills flags (kernels before 2026-11-24 left 0) */

__declspec(dllimport) int  myos_net_socket(int type);
__declspec(dllimport) int  myos_net_connect(int sock, uint32_t ip, uint16_t port);
__declspec(dllimport) int  myos_net_bind(int sock, uint16_t port);
__declspec(dllimport) int  myos_net_send(int sock, const void *data, uint16_t len);
__declspec(dllimport) int  myos_net_recv(int sock, void *buf, uint16_t max_len);
__declspec(dllimport) int  myos_net_sendto(int sock, uint32_t ip, uint16_t port,
                                           const void *data, uint16_t len);
__declspec(dllimport) int  myos_net_recvfrom(int sock, void *buf, uint16_t max_len,
                                             uint32_t *src_ip, uint16_t *src_port);
__declspec(dllimport) int  myos_net_close(int sock);
__declspec(dllimport) int  myos_net_transfer_to_pid(int sock, uint32_t target_pid);
__declspec(dllimport) void myos_net_getconfig(myos_net_config_t *info);

#define MYOS_IP_ADDR(a, b, c, d) \
    (((uint32_t)(a)) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

/* DNS */
__declspec(dllimport) uint32_t myos_dns_resolve(const char *hostname);

/* ========== IPv6 / Dual-Stack Networking API ========== */

#define MYOS_AF_INET   2
#define MYOS_AF_INET6  10

typedef struct {
    uint16_t family;    /* MYOS_AF_INET or MYOS_AF_INET6 */
    uint16_t port;
    union {
        uint32_t v4;
        uint8_t  v6[16];
    };
} myos_sockaddr_t;

typedef struct {
    uint8_t  linklocal[16];
    uint8_t  ip6[16];
    uint8_t  gateway6[16];
    uint8_t  dns6[16];
    uint8_t  prefix_len;
    int      configured6;
} myos_net_config6_t;

__declspec(dllimport) int  myos_net_socket2(int family, int type);
__declspec(dllimport) int  myos_net_connect2(int sock, const myos_sockaddr_t *addr);
/* A TCP connect that does not wait: 1 = on its way (MYOS_SOCKOPT_CONNECT tells how it goes; a poll reports POLL_OUT
 * when it is there, POLL_ERR when it failed), -1 = no way there */
__declspec(dllimport) int  myos_net_connect_start(int sock, const myos_sockaddr_t *addr);
typedef struct {                        /* what is open in the whole system */
    uint32_t pid;                       /* the process that holds it, 0 = nobody any more: it only comes to its orderly end */
    uint8_t  type;                      /* MYOS_SOCK_TCP, MYOS_SOCK_UDP */
    uint8_t  state;                     /* TCP: 2 listens, 3 / 4 SYN sent / received, 5 established, 6 / 7 FIN wait 1 / 2, 8 close wait, 9 closing, 10 last ACK, 11 TIME_WAIT */
    uint16_t pad;
    myos_sockaddr_t local, remote;      /* address 0 = any */
} myos_net_conn_t;
/* bind() with an address: 0, else -1 bad, -2 somebody has it, -3 somebody has it for himself alone, -4 no address of this computer, -5 bound already */
__declspec(dllimport) int  myos_net_bind_addr(int sock, const myos_sockaddr_t *addr);
__declspec(dllimport) int  myos_net_conns(myos_net_conn_t *out, int max);       /* how many there are; at most max are filled in */
__declspec(dllimport) int  myos_net_sendto2(int sock, const myos_sockaddr_t *addr,
                                             const void *data, uint16_t len);
__declspec(dllimport) int  myos_net_recvfrom2(int sock, void *buf, uint16_t max_len,
                                               myos_sockaddr_t *src_addr);
__declspec(dllimport) void myos_net_getconfig6(myos_net_config6_t *info);
__declspec(dllimport) int  myos_dns_resolve6(const char *hostname, uint8_t out[16]);
/* Every address of a name (at most 16): families 1 = IPv4, 2 = IPv6, 3 = both, IPv4 first (IPv6 only when this
 * machine can reach the IPv6 Internet).  Port 0.  Returns the number, 0 = none. */
__declspec(dllimport) int  myos_dns_resolve_all(const char *hostname, int families, myos_sockaddr_t *out, int max);
__declspec(dllimport) int  myos_icmpv6_ping(const uint8_t ip6[16], uint16_t seq, uint32_t timeout_ms);
/* One echo request ("ping") and what came of it.  Any number of programs at the same time. */
typedef struct {
    uint16_t family;        /* MYOS_AF_INET, MYOS_AF_INET6 */
    uint8_t  ttl;           /* how many routers it may pass, 0 = as usual; afterwards: what the answer had left */
    uint8_t  code;          /* afterwards: the reason that came with MYOS_ECHO_UNREACHABLE */
    uint16_t size;          /* bytes of data, at most 1472 (IPv6 1452); afterwards: of the answer */
    uint16_t status;        /* afterwards: MYOS_ECHO_... */
    uint32_t timeout_ms;
    uint32_t rtt_us;        /* afterwards: how long it took */
    uint8_t  addr[16];      /* whom (IPv4: the first four bytes); afterwards: who answered */
} myos_icmp_echo_t;
#define MYOS_ECHO_OK           0
#define MYOS_ECHO_TIMEOUT      1
#define MYOS_ECHO_EXPIRED      2        /* a router: too many routers on the way */
#define MYOS_ECHO_UNREACHABLE  3        /* somebody on the way says so (addr = our own address: nobody on this network has it) */
#define MYOS_ECHO_NOT_SENT     4        /* no network, no way there */
#define MYOS_ECHO_TOO_BIG      5
__declspec(dllimport) int  myos_icmp_echo(myos_icmp_echo_t *e);         /* returns e->status */

/* ========== Task / Scheduler API ========== */

__declspec(dllimport) void myos_task_yield(void);
__declspec(dllimport) void myos_task_sleep(uint32_t ticks);

/* ========== Framebuffer API (for gui.dll) ========== */

typedef struct {
    uint64_t fb_addr;
    uint64_t bb_addr;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t pitch;
    uint32_t fb_size;
} myos_fb_info_t;

typedef struct {
    int      x;
    int      y;
    uint8_t  buttons;       /* bit 0 left, 1 right, 2 middle, 3 / 4 side */
    uint8_t  remote;        /* 1 = a remote desktop client moved the pointer last; it draws the pointer itself; 2 = the host of this virtual machine shows it */
    uint16_t placed;        /* how often a program has put the pointer somewhere */
    int      dx, dy;        /* all steps of the mouse itself since the start, like the wheel: also when the pointer could not follow */
    int      wheel;
} myos_mouse_state_t;

__declspec(dllimport) int  myos_get_fb_info(myos_fb_info_t *info);
__declspec(dllimport) int  myos_map_fb_user(void);
__declspec(dllimport) int  myos_set_resolution(uint32_t width, uint32_t height);
__declspec(dllimport) int  myos_get_mouse_state(myos_mouse_state_t *state);

/* ========== Minimal GPU 3D / virgl API ========== */

typedef struct {
    uint32_t flags;
    uint32_t capset_id;
    uint32_t capset_version;
    uint32_t capset_size;
    uint32_t scanout_width;
    uint32_t scanout_height;
    uint32_t max_submit_size;
} myos_gpu3d_info_t;

typedef struct {
    uint32_t target;
    uint32_t format;
    uint32_t bind;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
} myos_gpu3d_resource_desc_t;

#define MYOS_GPU3D_INFO_DEVICE_PRESENT   0x00000001u
#define MYOS_GPU3D_INFO_SCANOUT_READY    0x00000002u
#define MYOS_GPU3D_INFO_VIRGL_ENABLED    0x00000004u
#define MYOS_GPU3D_INFO_CONTEXT_INIT     0x00000008u
#define MYOS_GPU3D_INFO_CAPSET_FOUND     0x00000010u
#define MYOS_GPU3D_INFO_CONTEXT_PROBE_OK 0x00000020u
#define MYOS_GPU3D_INFO_SUBMIT_PROBE_OK  0x00000040u
#define MYOS_GPU3D_INFO_SMOKE_PROBE_OK   0x00000080u
#define MYOS_GPU3D_INFO_DEVICE_FAILED    0x00000100u

__declspec(dllimport) int myos_gpu3d_query(myos_gpu3d_info_t *info);
__declspec(dllimport) int myos_gpu3d_context_create(void);
__declspec(dllimport) int myos_gpu3d_context_destroy(int handle);
__declspec(dllimport) int myos_gpu3d_submit(int handle, const void *cmd_data,
                                            uint32_t cmd_size, uint64_t *out_fence_id);
__declspec(dllimport) int myos_gpu3d_wait(int handle, uint64_t fence_id, uint32_t timeout_ticks);
__declspec(dllimport) int myos_gpu3d_smoke(int handle, uint32_t *out_first_pixel);
__declspec(dllimport) int myos_gpu3d_resource_create(int ctx_handle,
                                                     const myos_gpu3d_resource_desc_t *desc,
                                                     void *backing_ptr,
                                                     uint32_t backing_size);
__declspec(dllimport) int myos_gpu3d_resource_destroy(int resource_handle);
__declspec(dllimport) int myos_gpu3d_resource_readback(int resource_handle);

/* ========== System Info API ========== */

typedef struct {
    uint8_t seconds;
    uint8_t minutes;
    uint8_t hours;
    uint8_t day;
    uint8_t month;
    uint16_t year;
} myos_rtc_time_t;

__declspec(dllimport) uint32_t myos_get_free_pages(void);
__declspec(dllimport) uint32_t myos_get_total_pages(void);
/* Where the machine's memory is, in pages of 4 KB; answers how many values it wrote.  The values
 * MYOS_MEM_FREE .. MYOS_MEM_BASE add up to MYOS_MEM_RAM. */
enum {
    MYOS_MEM_RAM = 0, MYOS_MEM_FREE, MYOS_MEM_PROGRAMS, MYOS_MEM_SHARED, MYOS_MEM_GPU, MYOS_MEM_STANDBY, MYOS_MEM_FILECACHE,
    MYOS_MEM_PAGETABLES, MYOS_MEM_HEAP, MYOS_MEM_OBJECTS, MYOS_MEM_STACKS, MYOS_MEM_DISPLAY, MYOS_MEM_DRIVERS, MYOS_MEM_OTHER,
    MYOS_MEM_BASE, MYOS_MEM_SWAP_USED, MYOS_MEM_SWAP_TOTAL, MYOS_MEM_COUNT
};
__declspec(dllimport) int myos_mem_census(uint64_t *out, uint32_t count);
__declspec(dllimport) int      myos_rtc_read(myos_rtc_time_t *time);
__declspec(dllimport) void     myos_reboot(void);
__declspec(dllimport) int      myos_shutdown(void);   /* flush everything and power off (ACPI S5 / PSCI); returns only on failure */
__declspec(dllimport) int      myos_suspend(void);    /* suspend to RAM (ACPI S3, x86); 0 = the system resumed, -1 = refused/failed */
__declspec(dllimport) int      myos_power_event(void); /* pending ACPI button event: 1 power, 2 sleep, 0 none (cleared when read) */

/* ========== Extended Filesystem API ========== */

__declspec(dllimport) int  myos_copy(const char *src, const char *dst);
__declspec(dllimport) int  myos_drive_exists(char letter);
__declspec(dllimport) int  myos_get_volume_info(char letter, uint8_t *drive_id, uint32_t *size_mb, char *model);
__declspec(dllimport) int  myos_get_volume_label(char letter, char *label, uint32_t max_len);
__declspec(dllimport) int  myos_set_volume_label(char letter, const char *label);
__declspec(dllimport) char myos_current_drive(void);
__declspec(dllimport) int  myos_mount(char letter, uint8_t drive_id);
__declspec(dllimport) int  myos_unmount(char letter);   /* eject: 0 done, -2 files open, -1 not allowed */

/* ========== Task Management API ========== */

#define MYOS_TASK_UNUSED   0
#define MYOS_TASK_READY    1
#define MYOS_TASK_RUNNING  2
#define MYOS_TASK_SLEEPING 3
#define MYOS_TASK_BLOCKED  4
#define MYOS_TASK_ZOMBIE   5
#define MYOS_TASK_SUSPENDED 6

__declspec(dllimport) int      myos_exec(const char *filename, const char *cmdline);
__declspec(dllimport) int      myos_start_task(const char *filename, const char *cmdline);
__declspec(dllimport) int      myos_start_task_ex(const char *filename, const char *cmdline, uint32_t flags);
__declspec(dllimport) int      myos_start_task_captured(const char *filename, const char *cmdline, char *buf, uint32_t size);
__declspec(dllimport) int      myos_get_task_info(uint32_t index, char *name, uint32_t *state);
__declspec(dllimport) int      myos_task_kill(uint32_t pid);
__declspec(dllimport) int      myos_task_terminate(uint32_t pid, int exit_code);     /* ... with this exit code (0 / -1) */
__declspec(dllimport) int      myos_get_task_count(void);

/* ========== Extended Network API ========== */

__declspec(dllimport) int      myos_icmp_ping(uint32_t ip, uint16_t seq, uint32_t timeout_ms);
__declspec(dllimport) int      myos_net_is_up(void);
__declspec(dllimport) int      myos_arp_get_table(void *buf, uint32_t max_entries);
__declspec(dllimport) int      myos_tcp_get_state(int sock);
__declspec(dllimport) int      myos_random_bytes(void *buf, uint32_t len);

/* ========== Shared Memory API ========== */

__declspec(dllimport) void    *myos_alloc_shared(uint32_t size);

/* ========== Mode Switching API ========== */

__declspec(dllimport) int      myos_switch_to_text_mode(void);
__declspec(dllimport) int      myos_activate_gui(void);
__declspec(dllimport) int      myos_is_gui_active(void);

/* ========== Crash Notification API ========== */

typedef struct {
    char     filename[64];
    char     exception[48];
    uint64_t rip;
    uint64_t err_code;
    uint32_t pid;        /* PID of the crashed task */
    uint8_t  ring;
    uint8_t  trace_count;
    uint16_t _pad;
    uint64_t trace_frames[8];
} myos_crash_info_t;

/* Returns 1 and fills *info if a pending crash exists, 0 otherwise. */
__declspec(dllimport) int myos_get_pending_crash(myos_crash_info_t *info);

/* Returns the current task's PID. */
/* Process id (leader pid, also from worker threads). The calling task's own
 * id (thread id) is myos_thread_self(); for the main thread both are equal. */
__declspec(dllimport) uint32_t myos_get_pid(void);

/* Console output capture: redirect myos_print/myos_putchar to a buffer.
 * Set buf=NULL, size=0 to disable capture. */
__declspec(dllimport) int      myos_set_console_capture(char *buf, uint32_t size);
__declspec(dllimport) uint32_t myos_get_console_pos(void);

/* Cross-task capture and task monitoring (for live terminal output) */
__declspec(dllimport) int      myos_set_capture_for_pid(uint32_t pid, char *buf, uint32_t size);
__declspec(dllimport) uint32_t myos_get_capture_pos_for_pid(uint32_t pid);
__declspec(dllimport) int      myos_task_alive(uint32_t pid);

/* ========== Window Tracking API (for crash cleanup) ========== */

__declspec(dllimport) int myos_register_window(uint32_t win_id);
__declspec(dllimport) int myos_unregister_window(uint32_t win_id);
__declspec(dllimport) int myos_get_exited_task_windows(uint32_t *buf, uint32_t max);

/* ========== Signal Handling API ========== */

/* Signal numbers (Unix-compatible subset) */
#define MYOS_SIGINT   2
#define MYOS_SIGILL   4
#define MYOS_SIGTRAP  5
#define MYOS_SIGFPE   8
#define MYOS_SIGKILL  9
#define MYOS_SIGSEGV  11
#define MYOS_SIGALRM  14
#define MYOS_SIGTERM  15
#define MYOS_SIGCHLD  17
#define MYOS_SIGCONT  18
#define MYOS_SIGSTOP  19

#define MYOS_SIG_DFL  ((myos_signal_handler_t)0)
#define MYOS_SIG_IGN  ((myos_signal_handler_t)1)

typedef void (*myos_signal_handler_t)(int);

/* Register a signal handler.  Returns the previous handler.
 * Handler is one-shot: after delivery it reverts to SIG_DFL. */
__declspec(dllimport) myos_signal_handler_t myos_signal(int signum, myos_signal_handler_t handler);

/* Return from a signal handler (restores pre-signal context).
 * Normally called automatically by the sigreturn trampoline. */
__declspec(dllimport) void myos_sigreturn(void);

/* Send a signal to a task by PID.  Returns 0 on success, -1 on error. */
__declspec(dllimport) int myos_kill(uint32_t pid, int signum);
__declspec(dllimport) int myos_getpgid(uint32_t pid);
__declspec(dllimport) int myos_setpgid(uint32_t pid, uint32_t pgid);
__declspec(dllimport) int myos_setsid(void);
__declspec(dllimport) int myos_killpg(uint32_t pgid, int signum);
__declspec(dllimport) int myos_kill_all(int signum);

/* ========== IPC Pipes API ========== */

__declspec(dllimport) int  myos_pipe_create(int *read_end, int *write_end);
__declspec(dllimport) int  myos_pipe_read(int pipe_id, void *buf, uint32_t max_len);
__declspec(dllimport) int  myos_pipe_write(int pipe_id, const void *data, uint32_t len);
__declspec(dllimport) int  myos_pipe_close(int pipe_id);
__declspec(dllimport) int  myos_pipe_transfer_to_pid(int pipe_id, uint32_t target_pid);
__declspec(dllimport) int  myos_pipe_has_data(int pipe_id);
__declspec(dllimport) int  myos_pipe_peek(int pipe_id, void *buf, uint32_t max_len,
                                          int *bytes_available);
typedef struct {
    uint32_t bytes_available;
    uint32_t space_available;
    int32_t  read_closed;
    int32_t  write_closed;
    int32_t  active;
} myos_pipe_info_t;
__declspec(dllimport) int  myos_pipe_query(int pipe_id, myos_pipe_info_t *info);
__declspec(dllimport) int  myos_start_task_piped(const char *filename, const char *cmdline,
                                                 int stdin_pipe, int stdout_pipe);
__declspec(dllimport) int  myos_wait_pid(uint32_t pid);

typedef struct {
    uint32_t pid;
    int32_t  exit_code;
    uint32_t flags;
    uint32_t reserved;
} myos_wait_child_result_t;

#define MYOS_WAIT_CHILD_NOHANG    0x00000001u
#define MYOS_WAIT_CHILD_UNTRACED  0x00000002u
#define MYOS_WAIT_CHILD_CONTINUED 0x00000004u
#define MYOS_WAIT_CHILD_STOPPED   0x00010000u
#define MYOS_WAIT_CHILD_RESUMED   0x00020000u

__declspec(dllimport) int  myos_wait_child(myos_wait_child_result_t *result, uint32_t flags);
__declspec(dllimport) int  myos_wait_child_pgrp(myos_wait_child_result_t *result, uint32_t flags, uint32_t pgid);
__declspec(dllimport) int  myos_wait_child_pid(myos_wait_child_result_t *result, uint32_t flags, uint32_t pid);

/* ========== IPC Message Queues API ========== */

__declspec(dllimport) int  myos_msgq_create(const char *name);
__declspec(dllimport) int  myos_msgq_open(const char *name);
__declspec(dllimport) int  myos_msgq_send(int qid, uint32_t type,
                                           const void *data, uint32_t size);
__declspec(dllimport) int  myos_msgq_try_send(int qid, uint32_t type,
                                               const void *data, uint32_t size);
__declspec(dllimport) int  myos_msgq_recv(int qid, uint32_t type_filter,
                                           void *buf, uint32_t max_size,
                                           uint32_t *out_type, uint32_t *out_sender);
__declspec(dllimport) int  myos_msgq_try_recv(int qid, uint32_t type_filter,
                                               void *buf, uint32_t max_size,
                                               uint32_t *out_type, uint32_t *out_sender);
__declspec(dllimport) int  myos_msgq_close(int qid);
/* gate 22 (raw-id rule): a queue id acts only for a process holding the queue (created, opened by
 * name, inherited, granted).  grant = access for process pid without keeping the queue alive (only a
 * holder may grant); creator_pid = who made it (for a holder).  out_sender of a received message is
 * the sending process's pid. */
__declspec(dllimport) int  myos_msgq_grant(int qid, uint32_t pid);
__declspec(dllimport) int  myos_msgq_creator_pid(int qid);
/* gate 24: a queue name opens only for the creator's account (and SYSTEM / administrators) unless
 * the queue is public; an opener of a public queue may only send */
#define MYOS_MSGQ_PUBLIC 0x1
#define MYOS_MSGQ_CAPTURE_TOKEN 0x2
/* a display server's queue: processes of private USER sessions that may show windows reach it
 * (the command queue by name, to send; a window's event queue by the server's grant) */
#define MYOS_MSGQ_DISPLAY 0x4
#define MYOS_MSGQ_PORT 0x8          /* behind a completion port: room for as many messages as come */
__declspec(dllimport) int64_t myos_msgq_sender_sd_rights(int qid, const void *sd, unsigned size,
                                                         const uint32_t mapping[4], uint32_t rights);
__declspec(dllimport) int  myos_msgq_create_ex(const char *name, int flags);

/* ========== Named Shared Memory API (Handle-based) ========== */

/* Create a named shared memory region. Returns int shm_id (>= 0) or -1 on error.
 * Use myos_shm_map() to get the mapped address. */
__declspec(dllimport) int      myos_shm_create(const char *name, uint32_t size);

/* Open an existing named shared memory region. Returns int shm_id (>= 0) or -1. */
__declspec(dllimport) int      myos_shm_open(const char *name);

/* Map a shared memory region into the current address space. Returns pointer or NULL. */
__declspec(dllimport) void    *myos_shm_map(int shm_id);

/* Close/unmap a shared memory region. */
__declspec(dllimport) int      myos_shm_unmap(int shm_id);

/* Get the size of a shared memory region by handle. */
__declspec(dllimport) uint32_t myos_shm_get_size(int shm_id);

/* ========== Thread API (Phase 1) ========== */

/* Create a new thread sharing the current process's address space.
 * entry: function pointer (called with arg), stack_size: 0 = default (64KB).
 * Returns thread PID (tid) on success, -1 on failure. */
__declspec(dllimport) int   myos_thread_create(void (*entry)(void*), void *arg, uint32_t stack_size);

/* Exit the current thread with exit_code. Does not return. */
__declspec(dllimport) void  myos_thread_exit(int exit_code);

/* Wait for thread tid to finish. exit_code receives the thread's exit code (may be NULL).
 * Returns 0 on success, -1 on error. */
__declspec(dllimport) int   myos_thread_join(int tid, int *exit_code);

/* Get the current thread's PID. */
__declspec(dllimport) int   myos_thread_self(void);

/* Cancel (kill) a thread by PID. Returns 0 on success, -1 on error. */
__declspec(dllimport) int   myos_thread_cancel(int tid);

/* Suspend a thread (Win32 compatible). hThread is a unified handle or PID.
 * Returns previous suspend count, or -1 on error. */
__declspec(dllimport) int   myos_thread_create_suspended(void (*fn)(void *), void *arg, uint32_t stack_size);
__declspec(dllimport) int   myos_thread_suspend(int hThread);

/* Resume a thread. Returns previous suspend count, or -1 on error. */
__declspec(dllimport) int   myos_thread_resume(int hThread);

/* Set thread priority (0-7). Returns old priority, or -1 on error. */
__declspec(dllimport) int   myos_thread_set_prio(int hThread, int priority);

/* Get thread priority (0-7). Returns priority, or -1 on error. */
__declspec(dllimport) int   myos_thread_get_prio(int hThread);
__declspec(dllimport) int   myos_thread_create_remote(uint32_t process_id, void (*entry)(void *),
                                                      void *arg, uint32_t stack_size, uint32_t flags);
__declspec(dllimport) int   myos_handle_inherit(uint32_t child_pid, const int *handles,
                                                uint32_t count, uint32_t inherit_all);

/* Thread-local storage (TLS) */
__declspec(dllimport) int   myos_tls_alloc(void);               /* Allocate TLS slot, returns index */
__declspec(dllimport) int   myos_tls_set(int slot, void *value); /* Set value, returns 0 on success */
__declspec(dllimport) void *myos_tls_get(int slot);              /* Get value, returns NULL on error */

/* ========== Synchronisation API (Phase 2) ========== */

/* Mutex — mutual exclusion lock */
__declspec(dllimport) int  myos_mutex_create(void);
__declspec(dllimport) int  myos_mutex_create_ex(int flags);  /* flags: 0x1 = RECURSIVE */
__declspec(dllimport) int  myos_mutex_lock(int mutex_id);
__declspec(dllimport) int  myos_mutex_trylock(int mutex_id);
__declspec(dllimport) int  myos_mutex_unlock(int mutex_id);
__declspec(dllimport) void myos_mutex_destroy(int mutex_id);

#define MYOS_MUTEX_FLAG_RECURSIVE 0x1

/* Condition Variable — wait/signal mechanism */
__declspec(dllimport) int  myos_cond_create(void);
__declspec(dllimport) int  myos_cond_wait(int cond_id, int mutex_id);
__declspec(dllimport) int  myos_cond_signal(int cond_id);
__declspec(dllimport) int  myos_cond_broadcast(int cond_id);
__declspec(dllimport) void myos_cond_destroy(int cond_id);

/* Semaphore — counting semaphore */
__declspec(dllimport) int  myos_sem_create(int initial_value);
__declspec(dllimport) int  myos_sem_wait(int sem_id);
__declspec(dllimport) int  myos_sem_post(int sem_id);
__declspec(dllimport) void myos_sem_destroy(int sem_id);

/* ========== Socket-Multiplexing API (Phase 3) ========== */

/* Socket options */
#define MYOS_SOCKOPT_NONBLOCK   1
#define MYOS_SOCKOPT_RCVTIMEO   2
#define MYOS_SOCKOPT_SNDTIMEO   3
#define MYOS_SOCKOPT_REUSEADDR  4     /* 1 = SO_REUSEADDR, 2 = SO_EXCLUSIVEADDRUSE */
#define MYOS_SOCKOPT_V6ONLY    11     /* AF_INET6, before the bind: 0 = IPv4 comes in as well */
#define MYOS_SOCKOPT_KEEPALIVE  5
#define MYOS_SOCKOPT_NODELAY    6
#define MYOS_SOCKOPT_ERROR      7
#define MYOS_SOCKOPT_CONNECT    8     /* read only: 1 still connecting (myos_net_connect_start), 0 connected, -1 refused, -2 no answer, -3 ended by a reset */
#define MYOS_SOCKOPT_UNSENT    10     /* read only: bytes on their way or waiting that the peer has not acknowledged yet (TCP), -1 = an older kernel */
#define MYOS_SOCKOPT_ABORT      9     /* 1 = the close sends a reset and drops what is buffered (SO_LINGER with 0 seconds) */

/* Poll events */
#define MYOS_POLL_IN   0x01
#define MYOS_POLL_OUT  0x02
#define MYOS_POLL_ERR  0x04
#define MYOS_POLL_HUP  0x08

typedef struct {
    int      fd;
    uint16_t events;
    uint16_t revents;
} myos_pollfd_t;

__declspec(dllimport) int  myos_net_setopt(int sock, int option, int value);
__declspec(dllimport) int  myos_net_getopt(int sock, int option);
__declspec(dllimport) int  myos_net_listen(int sock, int backlog);
/* shutdown(): how 0 = SD_RECEIVE, 1 = SD_SEND (FIN once sent data is acked, receiving goes on),
 * 2 = SD_BOTH; 0 or -1 (2026-11-23) */
__declspec(dllimport) int  myos_net_shutdown(int sock, int how);
__declspec(dllimport) int  myos_net_accept(int sock);
__declspec(dllimport) int  myos_net_poll(myos_pollfd_t *fds, int nfds, int timeout_ms);
__declspec(dllimport) int  myos_net_getpeername(int sock, myos_sockaddr_t *addr);
__declspec(dllimport) int  myos_net_getsockname(int sock, myos_sockaddr_t *addr);

/* ========== High-Res Timer API (Phase 5) ========== */
__declspec(dllimport) uint64_t myos_timer_get_monotonic_us(void);
__declspec(dllimport) uint64_t myos_timer_get_realtime_us(void);
__declspec(dllimport) int      myos_timer_set(uint64_t delay_us, int signal_num);
__declspec(dllimport) int      myos_timer_cancel(int timer_id);
__declspec(dllimport) int      myos_timer_usleep(uint64_t us);

/* ========== mmap API (Phase 4) ========== */

/* Protection flags */
#define MYOS_PROT_READ   0x01
#define MYOS_PROT_WRITE  0x02
#define MYOS_PROT_EXEC   0x04
#define MYOS_PROT_GUARD  0x08   /* PAGE_GUARD: first access faults with STATUS_GUARD_PAGE_VIOLATION */
#define MYOS_PROT_COW    0x10   /* PAGE_WRITECOPY: first write gets a private copy of the page */

/* Map flags */
#define MYOS_MAP_FIXED   0x01
#define MYOS_MAP_LIMIT   0x20000000U /* addr is exclusive upper VA limit */
#define MYOS_MAP_TOP_DOWN 0x40000000U
#define MYOS_MAP_DECOMMIT 0x08000000U /* internal: unmap pages but keep VA reserved */
#define MYOS_MAP_COMMIT  0x10000000U  /* internal: commit pages inside a reservation */
#define MYOS_MAP_RESERVE 0x80000000U  /* internal: reserve VA without pages */

__declspec(dllimport) void *myos_mmap(void *addr, uint64_t size, uint32_t prot, uint32_t flags);
__declspec(dllimport) int   myos_mprotect(void *addr, uint64_t size, uint32_t prot);
/* MMU view of one page: MYOS_PROT_* (incl. MYOS_PROT_GUARD) or -1 if unmapped */
__declspec(dllimport) int   myos_vm_page_prot(const void *addr);
__declspec(dllimport) int   myos_munmap(void *addr, uint64_t size);
__declspec(dllimport) int   myos_mquery(void *addr, uint32_t *prot, uint64_t *size);

/* ========== Virtual Memory API (Handle-based) ========== */

/* Allocate contiguous virtual memory (page-aligned, backed by physical pages).
 * Returns int vmem_id (>= 0) on success, -1 on failure.
 * Use myos_vmalloc_get_addr() to get the mapped address. */
__declspec(dllimport) int      myos_vmalloc(uint32_t size);

/* Get the virtual address for a vmalloc handle. Returns NULL if invalid. */
__declspec(dllimport) void    *myos_vmalloc_get_addr(int vmem_id);

/* Free a vmalloc'd allocation by handle. */
__declspec(dllimport) void     myos_vfree(int vmem_id);

/* Map a single 4 KB page: virtual address → physical address.
 * Flags: 0x001=present, 0x002=writable, 0x004=user-accessible */
__declspec(dllimport) void     myos_vmm_map_page(uint64_t vaddr, uint64_t paddr, uint64_t flags);

/* Unmap a single 4 KB page. */
__declspec(dllimport) void     myos_vmm_unmap_page(uint64_t vaddr);

/* Resolve a virtual address to its physical address (0 if not mapped). */
__declspec(dllimport) uint64_t myos_vmm_get_physical(uint64_t vaddr);

/* Check if a virtual address is mapped (returns 1 or 0). */
__declspec(dllimport) int      myos_vmm_is_mapped(uint64_t vaddr);
__declspec(dllimport) int      myos_icache_sync(uint64_t addr, uint64_t len);   /* I-cache sync after writing code (ARM) */
/* Next mapped 4 KB page at or above vaddr and below limit (0 = none). */
__declspec(dllimport) uint64_t myos_vmm_next_mapped(uint64_t vaddr, uint64_t limit);

/* Inspect and clear raw page-table state for the current process. */
__declspec(dllimport) uint64_t myos_vmm_get_page_flags(uint64_t vaddr);
__declspec(dllimport) int      myos_vmm_clear_dirty(uint64_t vaddr);

/* ========== Dynamic Linking API (Phase 6) ========== */

/* Load a DLL at runtime. Returns handle (>0) or -1 on error. */
__declspec(dllimport) int         myos_dlopen(const char *filename);

/* Resolve a symbol from a loaded DLL. Returns function pointer or NULL. */
__declspec(dllimport) void       *myos_dlsym(int dll_handle, const char *symbol);

/* Close a DLL handle. Returns 0 on success, -1 on error. */
__declspec(dllimport) int         myos_dlclose(int dll_handle);

/* Get last error message from dlopen/dlsym/dlclose. Returns NULL if no error. */
__declspec(dllimport) const char *myos_dlerror(void);

/* ========== Clipboard API (Phase 8) ========== */

#define MYOS_CLIP_NONE   0
#define MYOS_CLIP_TEXT   1
#define MYOS_CLIP_BITMAP 2   /* a CF_DIB: BITMAPINFOHEADER (+ masks / palette) + pixels; WIN32SRV mirrors it */
#define MYOS_CLIP_RAW    3
#define MYOS_CLIP_FILES  4   /* "copy" or "move", then one path per line, UTF-8, '\n' between them */

/* Set clipboard contents (up to 64 MB). Returns 0 on success. */
__declspec(dllimport) int      myos_clipboard_set(const void *data, uint32_t size, uint32_t format);

/* Get clipboard contents. Returns bytes copied, 0 if empty, -1 on error.
 * buf NULL: max_size 0 = size of the contents, max_size 1 = change number (moves with every set / clear). */
__declspec(dllimport) int      myos_clipboard_get(void *buf, uint32_t max_size);

/* Get current clipboard format (MYOS_CLIP_*). */
__declspec(dllimport) uint32_t myos_clipboard_get_format(void);

/* The contents may come in several forms at the same time (text and a picture of it, files ...), and a form may be promised:
 * a Windows program makes it when somebody asks.  The calls above mean the first of text, picture, files that is there;
 * these know all of them:
 *   STATE   -> bit f = form f is there, bit f + 8 = it is promised, MYOS_CLIPS_PRIVATE = a password or the like
 *   READ    form, buffer, size | wait_ms << 32 -> bytes copied (buffer 0: how many there are), 0 = not there, -2 = promised, but
 *           not made within wait_ms; never wait in the desktop's own loop
 *   PUT     flags, myos_clip_item_t[n], n: these forms in place of everything -> the number of changes, -1 = error
 *   MAKE    number of changes, one item: a promise is kept (data 0: it cannot be made); WANTED: 0, uint32_t *number, ms << 32 -> the
 *           form somebody waits for, 0 = none (both for TRAYHOST.EXE, which talks to the Windows programs) */
#define MYOS_CLIPCTL_STATE   0
#define MYOS_CLIPCTL_READ    1
#define MYOS_CLIPCTL_PUT     2
#define MYOS_CLIPCTL_MAKE    3
#define MYOS_CLIPCTL_WANTED  4
#define MYOS_CLIPCTL_CLOSED  5      /* 1 = this is a virtual machine whose window keeps the clipboard to itself (VirtualBox: Devices > Shared Clipboard) */
#define MYOS_CLIPS_THERE(f)    (1 << (f))
#define MYOS_CLIPS_PROMISED(f) (1 << ((f) + 8))
#define MYOS_CLIPS_HAS(state, f) (((state) & (MYOS_CLIPS_THERE(f) | MYOS_CLIPS_PROMISED(f))) != 0)
#define MYOS_CLIPS_PRIVATE   0x10000
typedef struct { uint32_t form, size; const void *data; } myos_clip_item_t;     /* data 0 = a promise */
__declspec(dllimport) int myos_clipboard_ctl(int op, uint32_t form, void *buf, uint64_t size);

/* ========== Extended File I/O API (Phase 9) ========== */

#define MYOS_FLOCK_SHARED    0
#define MYOS_FLOCK_EXCLUSIVE 1
#define MYOS_FLOCK_UNLOCK    2

typedef struct {
    int      conflict;
    int      exclusive;
    uint32_t owner_pid;
    uint64_t start;
    uint64_t len;
} myos_flock_info_t;

/* Advisory file locking. Returns 0 on success, -1 on conflict/error. */
__declspec(dllimport) int myos_flock(int fd, int operation);
__declspec(dllimport) int myos_flock_range(int fd, int operation, uint64_t start,
                                           uint64_t len, myos_flock_info_t *conflict);
__declspec(dllimport) int myos_flock_query(int fd, int operation, uint64_t start,
                                           uint64_t len, myos_flock_info_t *conflict);

/* Truncate/extend an open file. Returns 0 on success. */
__declspec(dllimport) int myos_ftruncate(int fd, uint32_t new_size);
/* 64-bit positions/sizes (NTFS files beyond 4 GB); return 0 or -1 */
__declspec(dllimport) int myos_fseek64(int fd, int64_t offset, int origin, uint64_t *new_pos);
__declspec(dllimport) int myos_fsize64(int fd, uint64_t *size);
/* Positional read / write at `offset` (ReadFile / WriteFile with an OVERLAPPED offset): the shared
 * position of the open description is not used; with MYOS_PIO_UPDATE_POS it is set to offset + n
 * afterwards (a synchronous handle).  Returns the byte count or -1. */
#define MYOS_PIO_UPDATE_POS 1
#define MYOS_PIO_APPEND     2        /* a write at the end of the file, wherever that is when it is carried out; kernels before 2026-12-28 take the offset */
__declspec(dllimport) int myos_pread64(int fd, void *buf, uint32_t len, uint64_t offset, uint32_t flags);
__declspec(dllimport) int myos_pwrite64(int fd, const void *buf, uint32_t len, uint64_t offset, uint32_t flags);
__declspec(dllimport) int myos_ftruncate64(int fd, uint64_t new_size);
/* data and metadata of an open file on the disk (FlushFileBuffers); 0 or -1 */
__declspec(dllimport) int myos_fsync(int fd);
/* NTFS alternate data streams: UTF-8 name ("" = the unnamed stream) and size
 * of the index-th $DATA stream of a file; returns the name length, -1 at the
 * end.  "file:stream" paths open/delete a single stream. */
__declspec(dllimport) int myos_stream_enum(const char *path, int index, char *name, uint32_t cap, uint64_t *size);
/* The security descriptor (self-relative) of a file or directory on NTFS:
 * returns its size and copies it when it fits into cap; -1 when there is none */
__declspec(dllimport) int myos_file_get_security(const char *path, void *buf, uint32_t cap);
/* Replace the parts `info` names (1 owner, 2 group, 4 DACL, 8 SACL) of a file's
 * descriptor by those of the self-relative `sd`: 0 ok, -1 failed, -2 the volume
 * keeps no descriptors (FAT32), -3 the caller may not change it, -4 the new owner
 * is none of the caller's SIDs */
__declspec(dllimport) int myos_file_set_security(const char *path, const void *sd, uint32_t len, uint32_t info);
/* Kernel SID ids (tokens) <-> Windows SIDs: myos_sid_lookup returns the SID's
 * length and copies it when it fits (-1: unknown id); myos_sid_register returns
 * the id of a SID (0: not a SID).  Accounts are S-1-5-21-<machine>-RID. */
__declspec(dllimport) int myos_sid_lookup(uint32_t id, void *buf, uint32_t cap);
__declspec(dllimport) uint32_t myos_sid_register(const void *sid, uint32_t len);
/* Accounts (C:\MYOS\USERS.CFG).  Results < 0: -1 denied / wrong password,
 * -2 exists, -3 not found, -4 invalid (name, autologon account, last
 * administrator), -5 I/O.  myos_user_enum: info = RID | 0x80000000 admin |
 * 0x40000000 autologon | 0x20000000 has a password.  Adding/deleting needs
 * an administrator; a password may be changed by an administrator or by
 * the account itself with its old password.  myos_logon returns a token id
 * the calling process may make its own with myos_token_set (runas, login). */
#define MYOS_USER_ADMIN     0x80000000u
#define MYOS_USER_AUTOLOGON 0x40000000u
#define MYOS_USER_HAS_PW    0x20000000u
__declspec(dllimport) int myos_user_enum(int index, char *name, int cap, uint32_t *info);
__declspec(dllimport) int myos_user_add(const char *name, const char *password, int admin);
__declspec(dllimport) int myos_user_delete(const char *name);
__declspec(dllimport) int myos_user_passwd(const char *name, const char *old_password, const char *new_password);
__declspec(dllimport) int myos_logon(const char *name, const char *password);
__declspec(dllimport) int myos_user_rename(const char *old_name, const char *new_name);   /* administrators (OOBE) */
/* The name people read (UTF-8, up to 99 bytes, blanks and any letters); without one it is the account's name.  Set by administrators and the
 * account itself, "" takes it away.  Everything else here takes the account's own name; accname.h finds an account by either. */
__declspec(dllimport) int myos_user_full_name(const char *name, char *buf, int cap);
__declspec(dllimport) int myos_user_set_full_name(const char *name, const char *full);

/* Wait completion packets of Windows programs (kernel/waitpacket.h has the answers): "when this object is signalled, put this message into that queue".
 * object = the handle of an event, a semaphore, a process or a thread, port = the handle of the message queue; the message has the kind `type`. */
typedef struct {
    int port, object;
    unsigned char message[32];
    unsigned int size, type;
} myos_wait_packet_t;
#define MYOS_WAIT_PACKET_CREATE    0
#define MYOS_WAIT_PACKET_ASSOCIATE 1
#define MYOS_WAIT_PACKET_CANCEL    2
#define MYOS_WAIT_PACKET_CLOSE     3
__declspec(dllimport) int myos_wait_packet(int op, int packet, const myos_wait_packet_t *rq, int take_back);

/* Get file size by path (without opening). Returns size or -1. */
__declspec(dllimport) int myos_file_size(const char *path);

/* Create and open a temporary file. Returns fd or -1. */
__declspec(dllimport) int myos_tmpfile(void);

/* ========== Module / Allocation Queries ========== */

/* Get module handle by name. NULL = current EXE's base address. */
__declspec(dllimport) uint64_t myos_get_module_handle(const char *name);

/* Get module filename. handle=0 = current EXE. Returns length or 0. */
__declspec(dllimport) int      myos_get_module_filename(uint64_t handle, char *buf, int buf_size);

/* Get usable size of a kmalloc allocation. Returns 0 for NULL/invalid. */
__declspec(dllimport) uint32_t myos_alloc_size(void *ptr);

/* ========== SEH / Exception Handling ========== */

/* Lookup .pdata function entry for a given RIP (binary search).
 * Sets *image_base if found. Returns pointer to runtime_function_t or NULL. */
__declspec(dllimport) void    *myos_lookup_function_entry(uint64_t rip, uint64_t *image_base);

/* Register the userland SEH dispatcher. Called by seh_init(). */
__declspec(dllimport) void     myos_register_seh_dispatcher(uint64_t dispatcher, uint64_t return_addr);

/* Return from SEH dispatcher (restores pre-exception context). */
__declspec(dllimport) void     myos_seh_return(void);

/* ========== Extended Process API (Phase 10) ========== */

/* Get parent task's PID (0 if no parent). */
__declspec(dllimport) uint32_t myos_get_parent_pid(void);

/* Get command line of current task. Returns length copied. */
__declspec(dllimport) uint32_t myos_get_cmdline(char *buf, uint32_t max_size);

/* Start a task with environment variables.
 * env_str format: "KEY=VALUE\0KEY=VALUE\0\0" (double-NUL terminated).
 * Pass NULL for no env changes. Returns PID or -1. */
__declspec(dllimport) int myos_start_task_env(const char *filename, const char *cmdline,
                                               const char *env_str);
/* Like myos_start_task_env, but flags bit0 = create suspended. The child gets a
 * private copy of env_str (Windows semantics: ONLY those variables). */
__declspec(dllimport) int myos_start_task_env_ex(const char *filename, const char *cmdline,
                                                  const char *env_str, uint32_t flags);

typedef struct {
    uint32_t pid;
    uint32_t owner_pid;
    uint32_t parent_pid;
    uint32_t flags;
} myos_task_identity_t;

#define MYOS_TASK_IDENTITY_FLAG_THREAD 0x00000001u

/* Query whether a task id is a process leader or thread and return its owner process. */
__declspec(dllimport) int myos_task_query_identity(uint32_t pid, myos_task_identity_t *info);
/* Whether the current token may request virtual-memory rights on the process. */
__declspec(dllimport) int myos_process_vm_access(uint32_t pid);
__declspec(dllimport) int myos_handle_wrap_child_vm(uint32_t pid);
__declspec(dllimport) int myos_child_vm_reservation(int handle, uint64_t *base, uint64_t *size,
                                                   uint64_t limit, unsigned int flags);

/* ========== Named Pipes API ========== */

#define MYOS_NPIPE_MODE_BYTE    0
#define MYOS_NPIPE_MODE_MESSAGE 1
#define MYOS_NPIPE_MODE_MORE_INSTANCES 0x100   /* myos_npipe_create: another instance of an existing name is fine */
#define MYOS_NPIPE_MODE_INBOUND        0x200   /* ... the client only writes, the server only reads (pipe_configuration 0) */
#define MYOS_NPIPE_MODE_OUTBOUND       0x400   /* ... the client only reads (1); neither: both ways (2) */
#define MYOS_NPIPE_MODE_SYNC           0x800   /* ... the server end is for synchronous use: MYOS_NPIPE_CONFIG_SYNC in its pipe_configuration */
#define MYOS_NPIPE_SET_SYNC            0x100   /* myos_npipe_set_info(.., completion_mode | this): so is this end */
#define MYOS_NPIPE_CONFIG_SYNC         0x100
#define MYOS_NPIPE_CONFIG_EMPTY        0x200   /* myos_npipe_query: the next message for this end is an empty one */
#define MYOS_NPIPE_READ_MAILSLOT       2       /* read_mode of an end of a mailslot (myos_mailslot) */

#define MYOS_NPIPE_STATE_DISCONNECTED 1
#define MYOS_NPIPE_STATE_LISTENING    2
#define MYOS_NPIPE_STATE_CONNECTED    3
#define MYOS_NPIPE_STATE_CLOSING      4

#define MYOS_NPIPE_END_CLIENT         0
#define MYOS_NPIPE_END_SERVER         1

typedef struct {
    uint32_t pipe_type;
    uint32_t pipe_configuration;
    uint32_t maximum_instances;
    uint32_t current_instances;
    uint32_t inbound_quota;
    uint32_t read_data_available;
    uint32_t outbound_quota;
    uint32_t write_quota_available;
    uint32_t state;
    uint32_t pipe_end;
    uint32_t read_mode;
    uint32_t completion_mode;
} myos_npipe_info_t;

/* Create a named pipe (server). Returns npipe_id >= 0, -1 on error. */
__declspec(dllimport) int myos_npipe_create(const char *name, int max_instances,
                                             int buf_size, int mode);
/* Connect to a named pipe (client). Returns npipe_id >= 0, -1 on error. */
__declspec(dllimport) int myos_npipe_connect(const char *name);
/* WaitNamedPipe: 1 = an instance of that name can take a client now, 0 = all busy, -1 = no such pipe */
__declspec(dllimport) int myos_npipe_wait(const char *name);
/* pid of the client connected to a server endpoint (ImpersonateNamedPipeClient), -1 */
__declspec(dllimport) int myos_npipe_client_pid(int npipe_id);
/* process id of the client (which 0) or the server (1) of a connected pipe instance, from either end; -1 */
__declspec(dllimport) int myos_npipe_peer_pid(int npipe_id, int which);
/* the index-th named pipe name that exists (1; 0 = no more) - the listing of \\.\pipe\ */
__declspec(dllimport) int myos_npipe_enum(int index, char *name, int cap);
/* a myos_npipe_listen waiting on this server endpoint returns -2 (cancelled ConnectNamedPipe); the mark
 * stays until a listen takes it */
__declspec(dllimport) int myos_npipe_listen_abort(int npipe_id);
/* Exact file times on NTFS (100-ns units since 1601, UTC): t[0] creation, t[1] last write, t[2] change,
 * t[3] last access.  -1 on FAT32 / exFAT (use myos_get_filetime / myos_set_filetime there).
 * Set: a value of 0 leaves that time alone, t[2] is ignored. */
__declspec(dllimport) int myos_file_times_get(const char *path, uint64_t *t4);
__declspec(dllimport) int myos_file_times_set(const char *path, const uint64_t *t4);
/* Reparse points of NTFS (symbolic links, junctions): the REPARSE_DATA_BUFFER of `path` itself.
 * op 0: read into buf (returns the length; nothing is copied when len is too small; -1 = none),
 * op 1: set from buf / len, op 2: remove.  Paths walk through folder links; a link as the last
 * component is the link itself (MYOS_ATTR_REPARSE 0x40 in myos_get_attrib). */
#define MYOS_REPARSE_GET    0
#define MYOS_REPARSE_SET    1
#define MYOS_REPARSE_DELETE 2
#define MYOS_ATTR_REPARSE   0x40
__declspec(dllimport) int myos_reparse_ctl(const char *path, int op, void *buf, uint32_t len);
/* Server: wait for client connection. Returns 0 on success. */
__declspec(dllimport) int myos_npipe_listen(int npipe_id);
/* Server: enter listening state without blocking. */
__declspec(dllimport) int myos_npipe_begin_listen(int npipe_id);
/* Disconnect (server can reuse pipe). Returns 0 on success. */
__declspec(dllimport) int myos_npipe_disconnect(int npipe_id);
/* Read from named pipe. Returns bytes read, 0=EOF, -1=error. */
__declspec(dllimport) int myos_npipe_read(int npipe_id, void *buf, int len);
/* Write to named pipe. Returns bytes written, -1=error. */
__declspec(dllimport) int myos_npipe_write(int npipe_id, const void *data, int len);
/* One message a call for an end in message mode (pipes of message type keep where each write ends).  Bytes read - 0: an
 * empty message -, *more = bytes of it that found no room in the buffer; -2 = nobody writes any more, -1 = error. */
__declspec(dllimport) int myos_npipe_read_ex(int npipe_id, void *buf, int len, uint32_t *more);
/* A part of a message: rest bytes of it come with the next calls of this thread (0: it ends here). */
__declspec(dllimport) int myos_npipe_write_part(int npipe_id, const void *data, int len, uint32_t rest);
/* Query or update named-pipe metadata. */
__declspec(dllimport) int myos_npipe_query(int npipe_id, myos_npipe_info_t *info);
__declspec(dllimport) int myos_npipe_set_info(int npipe_id, int read_mode, int completion_mode);
__declspec(dllimport) int myos_npipe_peek(int npipe_id, void *buf, int len,
                                          int *bytes_available, int *bytes_left_this_message);

/* ========== Filesystem Notifications API ========== */

#define MYOS_FSNOTIFY_CREATE  0x01
#define MYOS_FSNOTIFY_DELETE  0x02
#define MYOS_FSNOTIFY_MODIFY  0x04
#define MYOS_FSNOTIFY_RENAME  0x08
#define MYOS_FSNOTIFY_OVERFLOW 0x40          /* event: changes were lost - rescan */
#define MYOS_FSNOTIFY_SUBTREE 0x80000000u   /* watch flag: the whole tree, paths relative to the directory */

typedef struct {
    uint32_t action;
    uint32_t name_len;
    char     filename[256];
} myos_fsnotify_event_t;

typedef struct {
    uint32_t active;
    uint32_t pending;
} myos_fsnotify_info_t;

/* Watch a directory for changes. Returns watch_id >= 0, -1 on error. */
__declspec(dllimport) int myos_fsnotify_watch(const char *path, uint32_t filter);
/* Read events (blocks if none). Returns count, -1 on error. */
__declspec(dllimport) int myos_fsnotify_read(int watch_id, myos_fsnotify_event_t *buf, int max);
/* Close watch. */
__declspec(dllimport) int myos_fsnotify_close(int watch_id);
/* Query watch state without blocking. */
__declspec(dllimport) int myos_fsnotify_query(int watch_id, myos_fsnotify_info_t *info);

/* ========== Unicode API ========== */

/* Convert UTF-8 to UTF-16LE. Returns uint16_t units written. */
__declspec(dllimport) int      myos_utf8_to_utf16(uint16_t *dst, int max,
                                                    const char *src, int src_len);
/* Convert UTF-16LE to UTF-8. Returns bytes written. */
__declspec(dllimport) int      myos_utf16_to_utf8(char *dst, int max,
                                                    const uint16_t *src, int src_units);
/* UTF-16 string length (code units). */
__declspec(dllimport) uint32_t myos_wcslen(const uint16_t *str);
/* Count codepoints in UTF-8 string. */
__declspec(dllimport) uint32_t myos_utf8_len(const char *str);

/* ========== Event Objects API ========== */

/* Create an event object. manual_reset=1: stays signaled until reset.
 * initial_state=1: created in signaled state.
 * Returns event_id >= 0, -1 on error. */
__declspec(dllimport) int myos_event_create(int manual_reset, int initial_state);

/* Named-object registry (Phase 4): register/open named primitives.
 * type: 1=event, 2=mutex, 3=semaphore, 4=section. */
__declspec(dllimport) int myos_named_obj_create (const char *name, int type, int id);
__declspec(dllimport) int myos_named_obj_open   (const char *name, int type);
__declspec(dllimport) int myos_named_obj_release(const char *name, int type);

/* Signal (set) an event. */
__declspec(dllimport) int myos_event_set(int event_id);
/* Reset event to non-signaled. */
__declspec(dllimport) int myos_event_reset(int event_id);
/* Wait for event. timeout_ms: -1=infinite, 0=poll. Returns 0=ok, -1=timeout. */
__declspec(dllimport) int myos_event_wait(int event_id, int timeout_ms);
/* Close/destroy event. */
__declspec(dllimport) int myos_event_close(int event_id);

/* ========== Unified Handle API ========== */

#define MYOS_HANDLE_TYPE_EVENT    1
#define MYOS_HANDLE_TYPE_PIPE     2
#define MYOS_HANDLE_TYPE_NPIPE    3
#define MYOS_HANDLE_TYPE_FILE     4
#define MYOS_HANDLE_TYPE_MUTEX    5
#define MYOS_HANDLE_TYPE_SEM      6
#define MYOS_HANDLE_TYPE_TASK     7
#define MYOS_HANDLE_TYPE_IOCP     8
#define MYOS_HANDLE_TYPE_MSGQ     9
#define MYOS_HANDLE_TYPE_TOKEN    10
#define MYOS_HANDLE_TYPE_JOB_CONTROLLER 11

/* Wrap a subsystem object into a unified handle. */
__declspec(dllimport) int myos_handle_wrap(int type, int subsystem_id);
__declspec(dllimport) int myos_handle_set_inheritable(int handle, int inheritable);
__declspec(dllimport) int myos_handle_get_inheritable(int handle);
/* Close a unified handle. */
__declspec(dllimport) int myos_handle_close(int handle);
/* Inspect a unified handle. Returns 0 / -1 on invalid handle. */
__declspec(dllimport) int myos_handle_get_type(int handle);
__declspec(dllimport) int myos_handle_get_id(int handle);
/* WaitForSingleObject. Returns 0=signaled, -1=timeout, -2=error. */
__declspec(dllimport) int myos_wait_single(int handle, int timeout_ms);
/* 0 = signalled, -1 = timeout, -2 = no such handle; MYOS_WAIT_LEFT = the caller has the mutex now, but its last owner ended with it
 * (WAIT_ABANDONED; from myos_wait_multiple: + the index) */
#define MYOS_WAIT_LEFT 0x80
#define MYOS_WAIT_TWICE (-4)   /* a wait for all of several objects names one of them twice */
/* Events, mutexes and semaphores by their handle, with the answers Windows gives.  -1 = no handle of the caller, -3 = another kind of object. */
#define MYOS_SYNC_EVENT_SET      1    /* these three: 0 / 1 = how it was before */
#define MYOS_SYNC_EVENT_RESET    2
#define MYOS_SYNC_EVENT_PULSE    3    /* who waits now goes on, it stays reset */
#define MYOS_SYNC_EVENT_STATE    4    /* 1 = set | 2 = manual reset */
#define MYOS_SYNC_MUTEX_RELEASE  5    /* how often the caller had taken it (1: he does not have it any more); -2 = he did not have it */
#define MYOS_SYNC_MUTEX_STATE    6    /* how often it is taken | 0x10000 by the caller | 0x20000 its owner has ended with it */
#define MYOS_SYNC_SEM_RELEASE    7    /* arg more: the count before; -2 = more than it may have, nothing changed */
#define MYOS_SYNC_SEM_STATE      8    /* the count | the most it may have << 32 */
#define MYOS_SYNC_SEM_LIMIT      9    /* arg = the most it may have */
#define MYOS_SYNC_QUEUE_DEPTH    10   /* a message queue (a completion port of Windows programs is one): how many wait in it */
__declspec(dllimport) long long myos_sync_ctl(int op, int handle, int arg);
/* WaitForMultipleObjects. Returns index (wait_any), 0 (wait_all), or <0. */
__declspec(dllimport) int myos_wait_multiple(int *handles, int count,
                                              int wait_all, int timeout_ms);

/* ========== Overlapped I/O API ========== */

#define MYOS_OVL_STATUS_PENDING   0
#define MYOS_OVL_STATUS_COMPLETE  1
#define MYOS_OVL_STATUS_ERROR     2

typedef struct {
    uint32_t internal;
    uint32_t internal_high;
    uint32_t offset;
    uint32_t offset_high;
    int      event_id;
} myos_overlapped_t;

/* Async read. Returns 0 if queued. */
__declspec(dllimport) int myos_fread_async(int fd, void *buf, uint32_t count,
                                            myos_overlapped_t *ovl);
/* Async write. Returns 0 if queued. */
__declspec(dllimport) int myos_fwrite_async(int fd, const void *data, uint32_t count,
                                             myos_overlapped_t *ovl);
/* Get result. wait=1 blocks until complete. Returns 0 on success. */
__declspec(dllimport) int myos_get_overlapped_result(myos_overlapped_t *ovl,
                                                      uint32_t *bytes, int wait);

/* ========== I/O Completion Ports API ========== */

/* Create IOCP. Returns iocp_id >= 0, -1 on error. */
__declspec(dllimport) int myos_iocp_create(int concurrent_threads);
/* Associate handle with IOCP. */
__declspec(dllimport) int myos_iocp_associate(int iocp_id, int handle, uint64_t key);
/* Dequeue completion. Blocks if empty. Returns 0 on success. */
__declspec(dllimport) int myos_iocp_dequeue(int iocp_id, uint32_t *bytes, uint64_t *key,
                                             myos_overlapped_t **ovl, int timeout_ms);
/* Post manual completion. */
__declspec(dllimport) int myos_iocp_post(int iocp_id, uint32_t bytes, uint64_t key,
                                          myos_overlapped_t *ovl);

/* ========== Security Descriptors API ========== */

#define MYOS_SID_EVERYONE   0x00000001
#define MYOS_SID_SYSTEM     0x00000002
#define MYOS_SID_ADMIN      0x00000003
#define MYOS_SID_USERS      0x00000004

#define MYOS_ACE_TYPE_ALLOW  0
#define MYOS_ACE_TYPE_DENY   1

#define MYOS_ACCESS_READ       0x0001
#define MYOS_ACCESS_WRITE      0x0002
#define MYOS_ACCESS_EXECUTE    0x0004
#define MYOS_ACCESS_DELETE     0x0008
#define MYOS_ACCESS_WRITE_ACL  0x0010
#define MYOS_ACCESS_WRITE_OWNER 0x0020
#define MYOS_ACCESS_ALL        0x003F

#define MYOS_SD_COMP_OWNER    0
#define MYOS_SD_COMP_GROUP    1
#define MYOS_SD_COMP_DACL     2
#define MYOS_SD_COMP_SACL     3

typedef struct {
    uint8_t  type;
    uint8_t  _pad;
    uint16_t access_mask;
    uint32_t sid;
} myos_ace_t;

/* Create security descriptor. dacl_data: array of myos_ace_t. */
__declspec(dllimport) int myos_sd_create(uint32_t owner, uint32_t group,
                                          const void *dacl_data, int dacl_len);
/* Get SD component. Returns bytes copied. */
__declspec(dllimport) int myos_sd_get(int sd_id, int component, void *buf, int max);
/* Set SD component. */
__declspec(dllimport) int myos_sd_set(int sd_id, int component, const void *data, int len);
/* Close/free SD. */
__declspec(dllimport) int myos_sd_close(int sd_id);
/* Attach SD to a kernel object (unified handle). */
__declspec(dllimport) int myos_sd_attach(int handle, int sd_id);
/* Get SD attached to handle. Returns sd_id or -1. */
__declspec(dllimport) int myos_sd_get_for_handle(int handle);

/* ========== Access Tokens API ========== */

#define MYOS_PRIV_SECURITY       0x01
#define MYOS_PRIV_TAKE_OWNERSHIP 0x02
#define MYOS_PRIV_DEBUG          0x04
#define MYOS_PRIV_IMPERSONATE    0x08
#define MYOS_PRIV_SHUTDOWN       0x10

/* Create token with SID, groups, privileges. Returns token_id >= 0. */
__declspec(dllimport) int myos_token_create(uint32_t sid, const uint32_t *groups,
                                             int n_groups, uint32_t privs);
/* Get current task's token. */
__declspec(dllimport) int myos_token_get_current(void);
/* Set current task's token. */
__declspec(dllimport) int myos_token_set(int token_id);
/* Get user SID from token. */
__declspec(dllimport) int myos_token_get_user(int token_id, void *buf, int max);
/* Get groups from token. Returns count. */
__declspec(dllimport) int myos_token_get_groups(int token_id, void *buf, int max);
/* Close/free token. */
__declspec(dllimport) int myos_token_close(int token_id);
/* Duplicate/query/adjust token metadata. */
__declspec(dllimport) int myos_token_duplicate(int token_id, int effective_only,
                                               int token_type, int impersonation_level);
__declspec(dllimport) int myos_token_filter(int token_id, uint32_t remove_priv_mask,
                                            const uint32_t *remove_groups,
                                            int remove_group_count);
__declspec(dllimport) int myos_token_get_privileges(int token_id, uint32_t *present,
                                                    uint32_t *enabled);
__declspec(dllimport) int myos_token_adjust_privileges(int token_id, int disable_all,
                                                       uint32_t enable_mask, uint32_t disable_mask,
                                                       uint32_t remove_mask, uint32_t *prev_present,
                                                       uint32_t *prev_enabled);
__declspec(dllimport) int myos_token_get_meta(int token_id, int *token_type,
                                              int *impersonation_level);
__declspec(dllimport) int myos_token_set_appcontainer(int token_id, const void *sid,
                                                      int sid_len, int restricted);
__declspec(dllimport) int myos_token_get_appcontainer(int token_id, void *sid_buf,
                                                      int max_len, int *sid_len,
                                                      int *restricted);
/* Open/process thread token ids and set thread impersonation. */
__declspec(dllimport) int myos_token_open_process(uint32_t pid);
__declspec(dllimport) int myos_token_open_thread(uint32_t pid);
__declspec(dllimport) int myos_token_impersonate_thread(uint32_t pid, int token_id,
                                                        int impersonation_level);
__declspec(dllimport) int myos_token_revert_thread(uint32_t pid);

/* ========== SRW Lock API ========== */

__declspec(dllimport) int  myos_srwlock_create(void);
__declspec(dllimport) int  myos_srwlock_acquire(int srwlock_id, int exclusive);
__declspec(dllimport) int  myos_srwlock_try_acquire(int srwlock_id, int exclusive);
__declspec(dllimport) int  myos_srwlock_release(int srwlock_id, int exclusive);
__declspec(dllimport) int  myos_srwlock_destroy(int srwlock_id);

/* Condition variable extensions */
__declspec(dllimport) int  myos_cond_wait_timeout(int cond_id, int mutex_id, int timeout_ms);
__declspec(dllimport) int  myos_cond_wait_srw(int cond_id, int srwlock_id, int timeout_ms, int exclusive);

/* ========== File Mapping API ========== */

/* Protection flags (match kernel FMAP_PAGE_* values) */
#define MYOS_FMAP_PAGE_READ       0x02
#define MYOS_FMAP_PAGE_READWRITE  0x04
#define MYOS_FMAP_PAGE_WRITECOPY  0x08

#define MYOS_FMAP_INFO_FILE_BACKED 0x00000001u

typedef struct {
    uint64_t size;
    uint32_t protect;
    uint32_t flags;
    uint32_t refcount;
    uint32_t view_count;
    uint32_t generation;   /* unique per mapping creation (kernel); detects id reuse */
} myos_file_mapping_info_t;

/* Create a file mapping. name may be NULL for anonymous.
 * fd=-1 for anonymous (pagefile-backed), >=0 for file-backed.
 * Returns mapping_id >= 0, or -1 on error. */
__declspec(dllimport) int myos_create_file_mapping(const char *name, int fd, int protect, uint64_t max_size);

/* Open an existing named mapping. Returns mapping_id or -1. */
__declspec(dllimport) int myos_open_file_mapping(const char *name);

/* Map a view into the current task's address space.
 * Returns user virtual address, or 0 on error. */
__declspec(dllimport) uint64_t myos_map_view_of_file(int mapping_id, uint64_t offset, uint64_t size);

/* Map a view at a fixed address when base_addr != 0.
 * Returns user virtual address, or 0 on error. */
__declspec(dllimport) uint64_t myos_map_view_of_file_ex(int mapping_id, uint64_t offset, uint64_t size, uint64_t base_addr);

/* A view with exactly the protection asked for.  how: PAGE_* | MYOS_VIEW_DOWN (the highest free place) | MYOS_VIEW_BELOW (where = the first address it
 * must not reach; else where = its address, 0 = any).  The address; 0 = no room, the place is taken or nothing there to map; 1 = the mapping or the
 * caller's reference does not allow writing. */
#define MYOS_VIEW_DOWN   0x100
#define MYOS_VIEW_BELOW  0x200
__declspec(dllimport) uint64_t myos_fmap_view_at(uint64_t what, uint64_t offset, uint64_t size, uint64_t where);
static inline uint64_t myos_fmap_view(int mapping_id, uint32_t how, uint64_t offset, uint64_t size, uint64_t where)
{
    return myos_fmap_view_at((uint64_t)how << 32 | (uint32_t)mapping_id, offset, size, where);
}

/* Unmap a view. Returns 0 on success. */
__declspec(dllimport) int myos_unmap_view_of_file(uint64_t vaddr);

/* Unmap a range inside a view. Returns 0 on success. */
__declspec(dllimport) int myos_unmap_view_of_file_range(uint64_t vaddr, uint64_t size);

/* Remap an existing view. new_vaddr==0 selects a free range. */
__declspec(dllimport) uint64_t myos_remap_view_of_file(uint64_t old_vaddr, uint64_t old_size,
                                                       uint64_t new_size, uint64_t new_vaddr);

/* Flush dirty pages to backing store (NOP for anonymous). Returns 0. */
__declspec(dllimport) int myos_flush_view_of_file(uint64_t vaddr, uint64_t size);

/* Close a mapping handle (decrements refcount). Returns 0. */
__declspec(dllimport) int myos_close_file_mapping(int mapping_id);
/* Add a reference to an open mapping (DuplicateHandle on a section); returns mapping_id or -1 */
__declspec(dllimport) int myos_dup_file_mapping(int mapping_id);
/* Give process child_pid its own reference to the mapping (section handle inheritance). */
__declspec(dllimport) int myos_inherit_file_mapping(int mapping_id, uint32_t child_pid);

/* Query mapping metadata. Returns 0 on success. */
__declspec(dllimport) int myos_query_file_mapping(int mapping_id, myos_file_mapping_info_t *info);

/* Shared copy-on-write PE images (kernel/kimg.c): the image of the PE file `path` (absolute, with a
 * drive letter) as a copy-on-write view of the kernel's shared image of that file - filled by the
 * kernel from the file (the caller's right to read it is checked), relocated for the address the first
 * process got.  want_base != 0: only there.  0 = mapped (out filled), -1 = not shareable (map a private
 * copy), -2 = want_base is taken, -3 = no memory.  flags: 0.  Unmap with myos_unmap_view_of_file(base). */
typedef struct {
    uint64_t base;          /* where the view is */
    uint64_t reloc_base;    /* the address the shared image is relocated for (its ImageBase field) */
    uint32_t image_size;    /* bytes of the view */
    uint32_t flags;         /* MYOS_IMAGE_* */
    uint32_t ms;            /* time the call took */
    uint32_t reserved;
} myos_image_map_t;
#define MYOS_IMAGE_FILLED   0x1u   /* this call filled the shared image */
#define MYOS_IMAGE_PE32     0x2u   /* 32-bit image */
#define MYOS_IMAGE_AT_RELOC 0x4u   /* the view is where the image is relocated for: no fixups left */
#define MYOS_IMAGE_PROTECTED 0x8u  /* the pages have the protections of their sections */
__declspec(dllimport) int myos_image_map_shared(const char *path, uint64_t want_base, uint32_t flags,
                                                myos_image_map_t *out);

/* Handle duplication */
__declspec(dllimport) int myos_handle_dup(int handle);                 /* a copy is not inheritable, whatever the source is */
#define MYOS_HANDLE_DUP_INHERIT 0x40000000                              /* myos_handle_dup_to_process(h | this, pid): the copy is inheritable */
__declspec(dllimport) int myos_handle_snapshot(uint32_t *values, uint32_t capacity);
__declspec(dllimport) int myos_handle_dup_to_process(int handle, uint32_t target_pid);
__declspec(dllimport) int myos_file_dup_to_process(int fd, uint32_t target_pid);
/* DuplicateHandle with a foreign SOURCE process: copy that process's handle/fd into the caller */
__declspec(dllimport) int myos_handle_dup_from_process(uint32_t src_pid, int handle);
__declspec(dllimport) int myos_file_dup_from_process(uint32_t src_pid, int fd);
__declspec(dllimport) int myos_debug_watch_write(uint64_t addr);   /* diagnostic HW write watchpoint */
__declspec(dllimport) int myos_file_dup2(int oldfd, int newfd);

/* Task enumeration */
typedef struct {
    uint32_t pid;
    char     name[32];
    uint32_t state;
    uint32_t priority;
} myos_task_info_t;
__declspec(dllimport) int myos_task_enum(myos_task_info_t *buf, int max_entries);
/* processes only (thread-group leaders), for the task manager: CPU time in ms since
 * start (all threads), user memory in KB, thread count, KB read from and written to files.
 * parent_pid: the process that started it, also when that one has ended meanwhile */
typedef struct {
    uint32_t pid, parent_pid;
    char     name[32];
    uint32_t state, priority;
    uint32_t mem_kb, threads;
    uint64_t cpu_ms;
    uint32_t user_rid, io_kb;
} myos_task_info_ex_t;
__declspec(dllimport) int myos_task_enum_ex(myos_task_info_ex_t *buf, int max_entries);
/* full path of a process's program (names in the lists above are cut to 31 characters); 0 / -1 */
__declspec(dllimport) int myos_task_exe_path(uint32_t pid, char *buf, uint32_t cap);
/* open mode (uint32) + path length (uint32) + opening path of a file descriptor; -1 = not an open file */
__declspec(dllimport) int myos_file_fdinfo(int fd, void *buf, uint32_t cap);
/* Windows byte-range locks of an open file, seen by every open of the file in every process and owned
 * by the open file (all handle copies): op 1 shared, 2 exclusive, 3 unlock this range, 4 unlock all.
 * 0 done, -1 no such file, -2 a lock is in the way, -3 no such lock, -4 no memory.  A read or write
 * a lock forbids fails with last error MYOS_ERR_LOCK_VIOLATION. */
#define MYOS_ERR_LOCK_VIOLATION 11
__declspec(dllimport) int myos_file_lock(int fd, int op, uint64_t start, uint64_t len);
/* Look a file up, make it, check who else has it open and open it in ONE step.  how = FMODE_* | one of MYOS_FILE_*:
 * with MYOS_FILE_NEW exactly one of any number of callers makes the file, the others get MYOS_ERR_ALREADY_EXISTS (lock files, unique names).
 * sharing = MYOS_SHARE(what I do with it, what others may do meanwhile), each 1 read, 2 write, 4 delete / rename; 0 = I do not take part (as with
 * myos_fopen).  *info: 1 opened, 2 made, 3 made anew; when somebody is in the way (MYOS_ERR_SHARING) his process id. */
#define MYOS_FILE_EXISTING      0x000
#define MYOS_FILE_NEW           0x100
#define MYOS_FILE_OR_NEW        0x200
#define MYOS_FILE_EMPTIED       0x300       /* must be there, is made anew */
#define MYOS_FILE_ANEW          0x400       /* made, or made anew */
#define MYOS_SHARE(mine, others) ((unsigned)(mine) | (unsigned)(others) << 8)
#define MYOS_ERR_SHARING        12
#define MYOS_ERR_PATH_NOT_FOUND 13
#define MYOS_ERR_IS_DIRECTORY   14
#define MYOS_ERR_MAPPED         15          /* a program has a view of it: it cannot be made anew */
__declspec(dllimport) int myos_open_ex(const char *path, uint32_t how, uint32_t sharing, uint32_t *info);
/* rename / move on one volume.  Without REPLACE: MYOS_ERR_ALREADY_EXISTS when the new name is taken.  With it the old file goes in the same step (never a
 * moment without a file of that name) - refused (MYOS_ERR_ACCESS_DENIED) when it is read-only or a program that says how it shares has it open. */
#define MYOS_RENAME_REPLACE     1
#define MYOS_RENAME_READONLY    2           /* also a read-only one */
#define MYOS_RENAME_SHARED      4           /* also one that is open, when whoever has it open lets others delete it (he keeps the old contents) */
__declspec(dllimport) int myos_rename_ex(const char *src, const char *dst, uint32_t flags);
/* hardware access for the user-mode Windows driver host: see kernel/drvhost.h (ops, request layout) */
__declspec(dllimport) long long myos_drv_ctl(uint32_t op, void *request);
/* threads of one process (task manager): the main thread first (is_main = 1), then
 * the others; returns the count or -1 for an unknown pid */
typedef struct {
    uint32_t tid, state, priority, is_main;
    uint64_t cpu_ms;
} myos_thread_info_t;
__declspec(dllimport) int myos_thread_enum_ex(uint32_t pid, myos_thread_info_t *buf, int max_entries);

/* Audio device capabilities */
typedef struct {
    uint32_t sample_rates;
    uint16_t max_channels;
    uint16_t bits_per_sample;
    char     name[32];
} myos_audio_caps_t;

/* Audio syscalls */
__declspec(dllimport) int      myos_audio_get_device_count(void);
__declspec(dllimport) int      myos_audio_get_device_caps(myos_audio_caps_t *caps);
__declspec(dllimport) int      myos_audio_open(uint32_t sample_rate, uint16_t bits, uint16_t channels);
__declspec(dllimport) void     myos_audio_close(void);
__declspec(dllimport) int      myos_audio_write(const void *buf, uint32_t size);
__declspec(dllimport) int      myos_audio_start(void);
__declspec(dllimport) int      myos_audio_stop(void);
__declspec(dllimport) uint32_t myos_audio_get_position(void);
__declspec(dllimport) void     myos_audio_set_volume(uint16_t left, uint16_t right);
/* Raw HDA codec verb (bits 27:20 NID, 19:8 verb id / 7:0 payload or 19:16 / 15:0); returns the response, 0xFFFFFFFF without a codec. Bring-up tool. */
__declspec(dllimport) uint32_t myos_hda_verb(uint32_t verb);
/* WLAN control: op 1 = up + scan, 2 = join (buf = "SSID\0passphrase\0"), 3 = status text into buf,
 * 4 = scan results text into buf, 5 = down.  Returns 0, a BSD errno, or -1 without a driver. */
__declspec(dllimport) int      myos_wlan_ctl(int op, char *buf, uint32_t len);
/* the keyboard layout's character for a make code (flags: 1 Shift, 2 AltGr), Latin-1; with 4 any character (UTF-16), | 0x10000 = an accent
 * that waits for the next letter; with 8: scancode = an accent, flags >> 16 = the letter behind it: both together or 0 */
__declspec(dllimport) int      myos_key_translate(uint32_t scancode, uint32_t flags);
/* kernel task name of a thread of this process (31 ASCII chars; shows up in task dumps) */
__declspec(dllimport) int      myos_thread_set_name(int tid, const char *name);
/* name of the named pipe behind a kernel endpoint id (diagnostics for inherited handles) */
__declspec(dllimport) int      myos_npipe_get_name(int endpoint, char *buf, int cap);
__declspec(dllimport) void     myos_audio_get_volume(uint16_t *left, uint16_t *right);
__declspec(dllimport) uint32_t myos_audio_get_free_space(void);

/* Console cursor/input */
__declspec(dllimport) int      myos_get_cursor(int *x, int *y);
__declspec(dllimport) void        myos_set_cursor(int x, int y);
__declspec(dllimport) int         myos_getchar(void);

/* Debugger */
__declspec(dllimport) int         myos_dbg_attach(const char *filename, const char *cmdline);
__declspec(dllimport) int         myos_dbg_detach(int target_pid);
__declspec(dllimport) int         myos_dbg_set_bp(int target_pid, unsigned long long addr);
__declspec(dllimport) int         myos_dbg_remove_bp(int target_pid, int bp_id);
__declspec(dllimport) int         myos_dbg_set_hw_bp(int target_pid, unsigned long long addr, int cond);
__declspec(dllimport) int         myos_dbg_remove_hw_bp(int target_pid, int bp_id);
__declspec(dllimport) int         myos_dbg_continue(int target_pid);
__declspec(dllimport) int         myos_dbg_step(int target_pid);
__declspec(dllimport) int         myos_dbg_read_mem(int target_pid, unsigned long long addr, void *buf, int len);
__declspec(dllimport) int         myos_dbg_write_mem(int target_pid, unsigned long long addr, const void *buf, int len);
__declspec(dllimport) int         myos_dbg_get_regs(int target_pid, unsigned long long *regs_buf);
__declspec(dllimport) int         myos_dbg_set_regs(int target_pid, const unsigned long long *regs_buf);
/* the x87 / SSE state (512-byte FXSAVE image) of another thread that is suspended; -1 for oneself */
__declspec(dllimport) int         myos_dbg_get_fpstate(int target_tid, void *fxsave512);
__declspec(dllimport) int         myos_dbg_set_fpstate(int target_tid, const void *fxsave512);

/* Per-task keyboard injection (GUI terminal → child) */
__declspec(dllimport) int         myos_send_key(uint32_t target_pid, char key);

/* Debug: virtual-to-physical address query */
__declspec(dllimport) uint64_t    myos_get_physical(uint64_t vaddr);

/* Debugger extensions */
__declspec(dllimport) int         myos_dbg_suspend(int target_pid);
__declspec(dllimport) int         myos_kbhit(void);

/* Wine integration — set wine_mode for DLL loading from /WINDOWS/SYSTEM32/ */
__declspec(dllimport) int         myos_set_wine_mode(uint64_t mode);
__declspec(dllimport) int         myos_wine_add_service_table(uint64_t index, const void *funcs, uint64_t limit);

/* Stop reasons (from dbg_get_regs regs_buf[20]) */
#define DBG_STOP_NONE           0
#define DBG_STOP_BREAKPOINT     1
#define DBG_STOP_SINGLE_STEP    2
#define DBG_STOP_HW_BREAKPOINT  3
#define DBG_STOP_CRASH          4
#define DBG_STOP_EXIT           5
#define DBG_STOP_INITIAL        6
#define DBG_STOP_USER_BREAK     7

/* ---- raw disk access for the installer (administrators only, 2026-11-09) ------------ */
typedef struct {
    uint32_t present, kind;              /* kind: 0 IDE, 1 AHCI, 2 NVMe, 3 USB, 4 the live system */
    uint64_t sectors;
    char     model[48];
    uint32_t is_boot;                    /* holds the C: volume */
    uint32_t nvol;                       /* mounted volumes on it (up to 4; index | 1 << 8 = the next four, see diskvols.h) */
    struct { uint8_t letter, fs_type, bde, pad[5]; uint64_t lba, sectors; } vol[4];     /* bde: an unlocked BitLocker volume, 1 + the drive number it can be read under decrypted (from sector 0) */
} myos_disk_info_t;
/* total and free bytes of the volume behind a drive letter (64 bit; myos_disk_info is the current drive in 32 bits) */
__declspec(dllimport) int myos_volume_space(char letter, uint64_t *total_bytes, uint64_t *free_bytes);
/* file system, removability, serial, label and size of the volume behind a drive letter (2026-11-20) */
typedef struct {
    uint32_t fs_type;              /* 1 FAT32, 2 NTFS, 3 exFAT, 4 a network drive, 5 a disc */
    uint32_t flags;                /* MYOS_VOL_REMOVABLE | MYOS_VOL_READONLY | MYOS_VOL_SYSTEM */
    uint32_t serial;
    uint32_t cluster_size;
    uint64_t total_bytes, free_bytes;
    char     label[48];            /* UTF-8 */
} myos_volume_info_t;
#define MYOS_VOL_REMOVABLE 1
#define MYOS_VOL_READONLY  2
#define MYOS_VOL_SYSTEM    4
#define MYOS_VOL_EJECTED   8   /* returned with 1: the letter was ejected, the medium is still plugged in */
/* 0 = mounted volume, 1 = ejected letter (flags only), -1 = no volume */
__declspec(dllimport) int myos_volume_info(char letter, myos_volume_info_t *info);
/* ---- formatting (FAT32 / exFAT / NTFS, 2026-11-20) ----
 * mode MYOS_FMT_VOLUME: the mounted volume `letter` (never C:) keeps its partition;
 * MYOS_FMT_RANGE: sectors [lba, lba+sectors) of disk `drive` (no mounted volume may overlap);
 * MYOS_FMT_DISK: new partition table (MBR below 2 TiB, GPT above or with MYOS_FMT_GPT) with one
 * partition over the whole disk.  fs_type 0 = keep / default.  USB volumes and disks may be
 * formatted by every account, others need an administrator.  Returns 0 (mounted at
 * result_letter) or -1 bad request / no rights, -2 in use (open files), -3 system disk,
 * -4 size or cluster size not possible, -5 I/O error, -6 another format runs; msg says why. */
#define MYOS_FMT_VOLUME 0
#define MYOS_FMT_RANGE  1
#define MYOS_FMT_DISK   2
#define MYOS_FMT_NEWPART 3  /* new partition in free space [lba, lba+sectors) of `drive` (aligned to 1 MiB), formatted */
#define MYOS_FMT_DELPART 4  /* delete the partition that starts at `lba` on `drive` (its volume goes offline) */
#define MYOS_FMT_FULL    1   /* write zeros over everything (otherwise quick format) */
#define MYOS_FMT_GPT     2
#define MYOS_FMT_NOMOUNT 4
typedef struct {
    uint32_t size;                 /* sizeof(myos_format_t) */
    uint32_t mode, fs_type, cluster, flags;
    char     letter;
    uint8_t  drive;
    uint16_t reserved;
    uint64_t lba, sectors;
    char     label[64];            /* UTF-8 */
    char     result_letter;        /* out */
    char     msg[127];             /* out: reason or summary (English) */
} myos_format_t;
typedef struct {
    uint32_t busy, percent;        /* percent of the sectors to write; busy 2 = a volume check runs (myos_volume_check) */
    uint64_t done, total;
    char     letter;
    uint8_t  fs_type, pad[2];
    int32_t  last_result;          /* result of the last format that ended */
} myos_format_status_t;
__declspec(dllimport) int myos_format(myos_format_t *f);
__declspec(dllimport) int myos_format_status(myos_format_status_t *s);
/* ---- volume check "chkdsk" (FAT32 / exFAT / NTFS, 2026-11-21) ----
 * Checks the volume behind `letter` under its lock (nothing changes while it runs) and writes a
 * report (English, one problem per line, the first 40 per pass) into text.  With flags
 * MYOS_CHECK_FIX (chkdsk /f; the volume must have no open files) the problems
 * are repaired and the volume checked again.  Returns the problems found (check) or left after
 * the repair (fix), -1 no volume / bad arguments / out of memory, -2 an NTFS volume needs an
 * administrator (the check reads every name; FAT32 and exFAT have no ACLs) or the volume is in
 * use (fix).  MYOS_CHECK_NEXT = nothing now, the volume is checked and repaired at the next start of
 * the computer (administrators; 0 = noted); the result is in C:\MYOS\CHKDSK.LOG then. */
#define MYOS_CHECK_FIX 1
#define MYOS_CHECK_PENDING 2       /* out: Windows has not closed this NTFS volume, changes are still in its journal */
#define MYOS_CHECK_NEXT 4          /* in: at the next start */
typedef struct {
    uint32_t size;                 /* sizeof(myos_check_result_t) */
    uint32_t fs_type;              /* out: 1 FAT32, 2 NTFS, 3 exFAT */
    uint32_t problems, files, dirs, cluster_size;   /* problems = found by the first pass */
    uint64_t bytes;                /* in files */
    uint64_t clusters, used;
    uint32_t text_len;
    uint32_t flags;                /* in: MYOS_CHECK_FIX, MYOS_CHECK_NEXT */
    uint32_t fixed, remaining;     /* out (fix): repairs made, problems left */
} myos_check_result_t;
__declspec(dllimport) int myos_volume_check(char letter, myos_check_result_t *res, char *text, uint32_t cap);
/* ---- BitLocker volumes (2026-11-28) ----
 * An unlocked volume becomes a drive of its own and gets a letter like any other volume.
 * LIST: index in; drive, lba, sectors, method, flags, letter out; -1 = no more.
 * UNLOCK: drive, lba, password (the 48-digit recovery password; "" = a suspended volume's clear key),
 *   flags MYOS_BDE_F_SAVE = remember it in C:\MYOS\BITLOCKER.CFG (opened at every boot then).
 * LOCK: letter.  Returns 0, or < 0 with the reason in msg. */
#define MYOS_BDE_LIST    1
#define MYOS_BDE_UNLOCK  2
#define MYOS_BDE_LOCK    3
#define MYOS_BDE_ENCRYPT 4      /* in: letter (NTFS, not C:); out: password = the new recovery password */
#define MYOS_BDE_RESEAL  5      /* in: password = path of the new kernel (C:\KERNEL.BIN when empty): TPM keys sealed for it too */
#define MYOS_BDE_BACKUP  6      /* in: letter (an unlocked volume), password = folder on another drive: its recovery password as a text file there; msg = the file */
#define MYOS_BDE_F_UNLOCKED    0x0001
#define MYOS_BDE_F_READONLY    0x0002
#define MYOS_BDE_F_RECOVERY    0x0004
#define MYOS_BDE_F_CLEARKEY    0x0008
#define MYOS_BDE_F_UNSUPPORTED 0x0010
#define MYOS_BDE_F_CONVERTING  0x0020   /* LIST: being encrypted now, pad[0] = percent done */
#define MYOS_BDE_F_FULL        0x0040   /* ENCRYPT: every sector (default: only the sectors NTFS has in use) */
#define MYOS_BDE_F_SAVE        0x0100
typedef struct {
    uint32_t size, op;
    uint32_t index, drive;
    uint64_t lba, sectors;
    uint32_t method, flags;
    char     letter, pad[7];
    char     password[64];
    char     msg[96];
} myos_bitlocker_t;
__declspec(dllimport) int myos_bitlocker_ctl(myos_bitlocker_t *rq);
/* ---- environment (cmd.exe-compatible shell, 2026-11-22) ----
 * myos_env_snapshot: the process environment "KEY=VALUE\0...\0\0"; returns its size (copied only
 * when it fits, so call with buf = 0 first).  myos_getenv_copy: the whole value of one variable
 * (myos_getenv hands out at most 255 characters); returns its length or -1 when not set. */
__declspec(dllimport) int myos_env_snapshot(char *buf, uint32_t cap);
__declspec(dllimport) int myos_getenv_copy(const char *key, char *buf, uint32_t cap);
/* bit 0: stdin comes from a pipe, bit 1: stdout goes to a pipe or file (redirected / piped
 * process), bit 2: stdout is the GUI terminal's console pipe (a console, not redirected) */
__declspec(dllimport) int myos_stdio_redirected(void);
/* myos_start_task_piped with flags: MYOS_PIPED_CONSOLE = the stdout pipe is a console window
 * (the GUI terminal shows it): the program sees a console, not a redirection */
#define MYOS_PIPED_CONSOLE 1
__declspec(dllimport) int myos_start_task_piped_ex(const char *path, const char *args, int stdin_pipe,
                                                   int stdout_pipe, uint32_t flags);
/* console size: the GUI terminal sets the text size of its window for its console pipe; a program
 * gets the size of its console (that window, or the text console) */
__declspec(dllimport) int myos_console_set_size(int pipe_id, int cols, int rows);
__declspec(dllimport) int myos_console_get_size(int *cols, int *rows);
/* handle (kernel event, manual reset) set while keys wait for this process: the console input
 * handle Windows programs wait on */
__declspec(dllimport) int myos_console_input_event(void);
/* bytes to standard output (pipe, GUI terminal or text console), NUL included; returns bytes written */
__declspec(dllimport) int myos_stdout_write(const void *buf, int len);
/* the GUI terminal reports its cursor after taking `consumed` bytes from the console pipe in all */
__declspec(dllimport) int myos_console_set_cursor(int pipe_id, int x, int y, uint32_t consumed);
typedef struct {
    int32_t cols, rows;            /* text size of the console window */
    int32_t cursor_x, cursor_y;    /* screen coordinates */
    int32_t flags;                 /* 1 = a GUI terminal window, 2 = the cursor is known */
} myos_console_info_t;
/* size and cursor of this program's console (waits until the terminal took the last output) */
__declspec(dllimport) int myos_console_get_info(myos_console_info_t *info);
/* GetConsoleProcessList: the caller, then the other processes on its console (newest first);
 * returns how many there are (can be more than max; 0 = no console) */
__declspec(dllimport) int myos_console_process_list(uint32_t *pids, int max);
/* which console a process has (kernel/syscall.c sys_console_ctl): */
#define MYOS_CONSOLE_NEW       0   /* (pipe or -1, cols | rows << 16 or 1 = no window): the caller's own console; 1 = its output is redirected, that stays */
#define MYOS_CONSOLE_NONE      1   /* (1 at the start of a program): the caller has none any more */
#define MYOS_CONSOLE_JOIN      2   /* (pid, 0 = the parent): the console of that process; -1 not allowed, -2 it has none */
#define MYOS_CONSOLE_LIST      3   /* (pipe, uint32_t *pids, max): who is on the console behind this pipe */
#define MYOS_CONSOLE_KEYS      4   /* (pipe): the process its keys go to, 0 = none */
#define MYOS_CONSOLE_SET_TITLE 5   /* (pipe or -1 = the caller's, text) */
#define MYOS_CONSOLE_GET_TITLE 6   /* (pipe or -1, buf, cap): length, -1 none */
#define MYOS_CONSOLE_SHOW      7   /* (SW_...): for the window of the caller's console */
#define MYOS_CONSOLE_SHOWN     8   /* (pipe): last SW_... | count << 8 */
__declspec(dllimport) int64_t myos_console_ctl(int op, uint64_t a, uint64_t b, uint64_t c);
/* VirtualQueryEx of another process: out[0] MYOS_VMQ_* flags of addr's page, out[1]/out[2] base and
 * size of the block holding it (0 = none), out[3] kind (1 kernel allocation, 2 kernel reservation,
 * 3 mmap region with MMAP_PROT_* << 8), out[4] bytes from the page with the same flags, out[5] 0.
 * Returns 0, -1 (no access / no such process) or -2 (address space gone). */
#define MYOS_VMQ_PRESENT 0x01   /* has memory (mapped, or in the pagefile) */
#define MYOS_VMQ_WRITE   0x02   /* writable (a lazily committed page too) */
#define MYOS_VMQ_EXEC    0x04
#define MYOS_VMQ_COW     0x08   /* copy-on-write page of a shared image */
#define MYOS_VMQ_ANON    0x10
#define MYOS_VMQ_GUARD   0x20
#define MYOS_VMQ_SWAPPED 0x40
#define MYOS_VMQ_USER    0x80
#define MYOS_VMQ_XONLY   0x100  /* PAGE_EXECUTE (it can be read all the same) */
__declspec(dllimport) int myos_vm_query_remote(int pid, unsigned long long addr, unsigned long long *out);
/* the next named file mapping at table index >= from whose name starts with prefix: its index, the
 * name in name[cap]; -1 = none.  Names only (ntdll lists other processes' symbolic links with it). */
__declspec(dllimport) int myos_fmap_next_name(const char *prefix, int from, char *name, int cap);
/* References to file mappings with an access mask (2026-11-23).  A process reaches a mapping (view,
 * duplicate, inheritance, close, query) only through a reference of its own; a view is shared and
 * writable only with write access to a writable mapping, copy-on-write otherwise.  The calls without
 * a mask (myos_dup_file_mapping, myos_inherit_file_mapping) pass the caller's full access. */
#define MYOS_FMAP_ACC_R  1
#define MYOS_FMAP_ACC_W  2
#define MYOS_FMAP_ALIAS  4   /* with _R: the reference of a read-only alias handle (kernel/fmapping.h FMAP_REF_ALIAS) */
/* one more reference for the caller, access = its own & access; mapping_id or -1 (no reference) */
__declspec(dllimport) int myos_fmap_dup_ex(int mapping_id, int access);
/* a reference for process pid (the caller's child, or a process it may reach: same account, SYSTEM,
 * SeDebugPrivilege), access = the caller's own & access; mapping_id or -1 */
__declspec(dllimport) int myos_fmap_inherit_ex(int mapping_id, unsigned int pid, int access);
/* DuplicateHandle with a foreign source process: a reference for the caller copied from process
 * src_pid's (which must hold one; the caller must reach it), access = the source's & access */
__declspec(dllimport) int myos_fmap_dup_from(unsigned int src_pid, int mapping_id, int access);
/* Move one section reference between task handles with PROCESS_DUP_HANDLE.
 * -1 denotes the caller, a zero target closes the source. Returns the granted access or -1. */
__declspec(dllimport) int myos_fmap_transfer_ref(int mapping_id, int from, int to, int source_access, int target_access);
/* Named mappings with the creator's security descriptor (NULL = only the creator's account; SYSTEM and
 * administrators always): desired = SECTION_* / GENERIC_* access to an existing name (0 = as much as
 * allowed).  mapping_id, -1, or -2 = a name the caller may not open (STATUS_ACCESS_DENIED). */
typedef struct {
    const char *name;            /* NULL = anonymous */
    int32_t     fd;              /* -1 = pagefile-backed */
    int32_t     protect;         /* MYOS_FMAP_PAGE_* */
    uint64_t    max_size;
    const void *sd;              /* self-relative security descriptor for a new named mapping, or NULL */
    uint32_t    sd_len;
    uint32_t    desired;
} myos_fmap_create_args_t;
__declspec(dllimport) int myos_fmap_create_ex(const myos_fmap_create_args_t *args);
__declspec(dllimport) int myos_fmap_open_ex(const char *name, unsigned int desired);
/* A SEC_RESERVE section (pagefile-backed, pages reserved until committed through a view; the commit
 * belongs to the section): op 0 = the new mapping starts with every page reserved (before its first
 * view), 1 = pages [first, first + count) are committed, 2 = the run of equal state from page first
 * (at most count pages, 0 = to the end) -> (pages << 1) | committed.  -1 = not such a section / not
 * the caller's.  Bookkeeping for VirtualQuery; the pages have memory either way. */
#define MYOS_FMAP_COMMIT_RESERVE 0
#define MYOS_FMAP_COMMIT_COMMIT  1
#define MYOS_FMAP_COMMIT_QUERY   2
__declspec(dllimport) int myos_fmap_commit(int mapping_id, int op, unsigned int first, unsigned int count);
/* CreateProcess with inheritance: the caller's files fds[0..n) appear in its new, still suspended child
 * under the same numbers (handle 0x4000 + fd keeps its value); returns how many were placed, -1 */
__declspec(dllimport) int myos_file_inherit(unsigned int pid, const int *fds, int n);
/* NtTerminateProcess(NULL): every other thread of the calling process ends, the caller goes on (its
 * DLL detach runs next); only the process's main thread may call it (else -1).  A process still
 * alive timeout_ms later (500..60000) is killed. */
__declspec(dllimport) int myos_terminate_other_threads(unsigned int timeout_ms);
/* the redirected stdin (a plain pipe) in bulk, binary-safe: len > 0 blocks for >= 1 byte (0 = EOF);
 * len == 0 asks without blocking: bytes waiting, -2 = EOF.  -1 = stdin is no plain pipe. */
__declspec(dllimport) int myos_stdin_read(void *buf, unsigned int len);
/* the next program this process starts gets pipe as its stdin (which 0) or stderr (which 2); -1 clears.
 * Keep your own reference until the start returned, then close it (the child holds its own). */
__declspec(dllimport) int myos_std_next(int which, int pipe);
/* bytes to the program's stderr: its own pipe when it has one (myos_stdio_redirected bit 4), else stdout */
__declspec(dllimport) int myos_stderr_write(const void *buf, int len);
/* reset the machine at once, without writing caches (RESCUE.EXE, when the clean reboot hangs);
 * administrators only, magic MYOS_HARD_RESET_MAGIC; returns only on failure */
#define MYOS_HARD_RESET_MAGIC 0x52455345u
__declspec(dllimport) int myos_hard_reset(uint32_t magic);
/* the keys waiting for this program, not taken (returns how many were copied) */
__declspec(dllimport) int myos_console_peek(char *buf, int max);
/* the next program this process starts gets a pseudo console: typed text from named pipe endpoint
 * in_ep, its console output (VT) to out_ep (in_ep < 0 cancels) */
__declspec(dllimport) int myos_pty_attach_next(int in_ep, int out_ep, int cols, int rows);
/* ResizePseudoConsole: the programs attached to the pseudo console writing to out_ep get the new
 * size; returns how many */
__declspec(dllimport) int myos_pty_resize(int out_ep, int cols, int rows);
/* diagnostics into the kernel log only (serial, C:\KERNEL.LOG), never into the program's output */
__declspec(dllimport) int myos_log_write(const char *text);
/* ---- the devices of the machine (Device Manager, 2026-11-11) ---- */
#define MYOS_DEV_BUS_PCI    1
#define MYOS_DEV_BUS_USB    2
#define MYOS_DEV_BUS_VIRTIO 3
typedef struct {
    uint32_t bus;                 /* MYOS_DEV_BUS_* */
    uint32_t vendor, device, subsys;
    uint32_t class_code;          /* PCI: class << 16 | subclass << 8 | prog-if; USB: class << 16 | subclass << 8 | protocol; virtio: device type */
    uint32_t location;            /* PCI: bus << 16 | slot << 8 | function; USB: controller << 16 | root port << 8 | hub depth; virtio: slot */
    uint32_t irq;                 /* USB: the speed code instead (1 full, 2 low, 3 high, 4 super) */
    uint32_t flags;               /* bit 0: a driver uses the device, bit 2: it has one, but is not in use (a second WLAN adapter); PCI: revision in bits 16..23 */
    char     driver[24];          /* its name, "" = none */
} myos_device_info_t;
/* WoW64: op 0 = selectors (32-bit code | TEB segment << 16 | data << 32; 0 = none), op 1 = arg is the thread's 32-bit TEB (FS is loaded) */
__declspec(dllimport) uint64_t myos_wow64_ctl(uint64_t op, uint64_t arg);
/* exit code of a process, also long after it ended: 1 = still running, 0 = ended (*code filled), -1 = unknown pid */
__declspec(dllimport) int myos_task_exit_status(uint32_t pid, int32_t *code);
/* when the live task (process or thread) `pid` got its pid, in the microseconds of myos_timer_get_monotonic_us;
 * 0 = ok, -1 = no such task (2026-11-25: Windows programs compare process creation times) */
__declspec(dllimport) int myos_task_create_time(uint32_t pid, uint64_t *us);
/* times in units of 100 ns: what 0 = thread id, 1 = process id with all its threads: made, ended (FILETIMEs, 0 = runs), kernel,
 * user time; what 2 = processor number id: idle, kernel + idle, user, 0.  0 = filled, -1 = no such one */
__declspec(dllimport) int myos_task_times(uint32_t id, uint32_t what, uint64_t out[4]);
__declspec(dllimport) int myos_token_filter_ex(int id, uint32_t remove_privs, const uint32_t *disable, int ndisable, const uint32_t *restrict_sids, int nrestrict);
/* kind 0 = deny-only SIDs, 1 = restricting SIDs, 2 = has a restricting list (even if empty). */
__declspec(dllimport) int myos_token_policy_sids(int id, int kind, uint32_t *ids, int capacity);
__declspec(dllimport) int myos_token_integrity(int id);
__declspec(dllimport) int myos_token_lower_integrity(int id, int level);
#define MYOS_START_ACCESS_DENIED (-2)
__declspec(dllimport) int myos_start_task_token(const char *name, const char *cmd, const char *env, uint64_t flags, int token, int job_event);
__declspec(dllimport) int myos_job_configure(int event, unsigned process_limit);
__declspec(dllimport) int myos_job_configure_memory(int event, unsigned limit, unsigned flags, unsigned ui, uint64_t bytes);
__declspec(dllimport) int myos_job_configure_ex(int event, unsigned limit, unsigned flags, unsigned ui);
/* pid 0 selects the calling process; ui selects UI restrictions or limit flags. */
__declspec(dllimport) int myos_job_policy(uint32_t pid, int ui);
struct myos_job_atom_req;
__declspec(dllimport) int myos_job_atom(unsigned op, struct myos_job_atom_req *req);
__declspec(dllimport) int myos_job_start_ui_service(void);
/* op 0: marks a child this process created as running on the interactive desktop: inside a job
 * with UI restrictions (private USER session) it may still show its own windows.  0 / -1
 * op 1: 1 / 0 = pid has the mark (for the process itself and its session's USER server), else -1 */
__declspec(dllimport) int myos_job_ui_display(uint32_t pid, int op);
/* shared pages (mapped in every process) that only the caller's process and the processes named
 * with myos_shared_grant may write; everyone may read (flags 1).  Window canvases. */
#define MYOS_SHARED_RESTRICTED 1
__declspec(dllimport) void *myos_alloc_shared_ex(uint32_t size, uint32_t flags);
__declspec(dllimport) int myos_shared_grant(void *addr, uint32_t pid);
/* battery and mains state (Surface Laptop 3 and newer: read from the machine's controller on
 * demand; 0 = read, -1 = nothing reports them here - note says why) */
typedef struct {
    uint32_t valid, battery_present, ac_online;
    uint32_t state;             /* bit 0 discharging, bit 1 charging, bit 2 critical */
    uint32_t percent;
    uint32_t unit_ma;           /* 0: mWh / mW, 1: mAh / mA */
    uint32_t remaining, full, design, rate, voltage_mv, design_voltage_mv, cycles;
    uint32_t reserved[3];
    char     note[96];
} myos_power_info_t;
__declspec(dllimport) int myos_power_info(myos_power_info_t *out);
/* 1 = the process actor_pid may signal / close the process target_pid (same account, SYSTEM, an
 * administrator), 0 = not, -1 = no such process. */
__declspec(dllimport) int myos_task_may_control(uint32_t actor_pid, uint32_t target_pid);
/* Measured fan speed in RPM, zero if stopped, negative if unavailable. */
__declspec(dllimport) int myos_fan_rpm(void);
/* pagefile: v[0] mode (0 automatic, 1 fixed maximum, 2 off, 3 none), v[1] size, v[2] maximum, v[3] in use,
 * v[4] RAM, v[5] automatic maximum, v[6] configured size (bytes), v[7] pages out << 32 | in */
__declspec(dllimport) int myos_pagefile_info(uint64_t v[8]);
/* system restore points: op 0 list ("NAME|kind description\n" newest first, returns the count), 1 create(arg = description),
 * 2 restore at the next start(arg = name), 3 delete(name), 4 cancel the staged restore, 5 staged name -> buf; -2 = not an administrator */
__declspec(dllimport) int myos_restore_ctl(int op, const char *arg, char *buf, uint32_t cap);
/* inbound firewall: op 0 "on|off\n" + one rule per line (tcp:N, udp:N, program:NAME) into buf, returns the blocked count;
 * 1 reload C:\MYOS\FIREWALL.CFG (administrators; returns 1 on / 0 off); 2 blocked count */
__declspec(dllimport) int myos_firewall_ctl(int op, char *buf, uint32_t cap);
/* TPM 2.0: op 0 = a text (manufacturer, random numbers, PCR values) into buf; returns 1 present, 0 none, -1 error */
__declspec(dllimport) int myos_tpm_ctl(int op, char *buf, uint32_t cap);
/* Network drives: shares of Windows machines, NAS boxes, Samba (SMB 2 / 3; kernel fs/smbfs.c).
 * myos_netuse(op, rq): op 0 = the index-th connected drive (-1 = no more; server gets the whole
 * UNC name), 1 = connect (letter 0 = the first free one from Z: down; password is wiped by the
 * call), 2 = disconnect letter.  0 = done; else negative, with the reason in words in message
 * (-11 = user name or password refused, -12 = no such share, -10 = server not reachable,
 * -100 = letter in use / none free, -101 = files are open on the drive, -102 = the drive belongs
 * to another account).  A drive belongs to the account that connected it; other accounts cannot
 * use it.  A share that is connected is also reached by its UNC name (\\server\share\file). */
typedef struct {
    uint32_t size;                 /* sizeof(myos_netuse_t) */
    char     letter;
    uint8_t  persistent;
    uint8_t  encrypt;              /* connect: encrypt everything (SMB 3); list: 0 no, 1 AES-128-CCM, 2 AES-128-GCM */
    uint8_t  pad;
    uint32_t port;                 /* 0 = 445 */
    uint32_t index;                /* op 0 */
    uint32_t state, dialect, signing;   /* op 0: connected now, SMB dialect (0x0311 ...), requests signed */
    char     server[96], share[96], user[96], domain[64], password[128];
    char     message[160];
} myos_netuse_t;
#define MYOS_NETUSE_LIST       0
#define MYOS_NETUSE_CONNECT    1
#define MYOS_NETUSE_DISCONNECT 2
#define MYOS_NETUSE_SHARES     3    /* the shares of rq->server as lines "name<TAB>type<TAB>remark" in buf; returns their number */
#define MYOS_VOL_NETWORK       16   /* myos_volume_info flags: a network drive */
#define MYOS_VOL_HOST          32   /* ... and it is a folder of the computer in whose window MyOS runs (VMware, VirtualBox) */
#define MYOS_VOL_CDROM         64   /* a CD, DVD or Blu-ray disc (fs_type 5: ISO 9660 or UDF, always read-only) ... */
#define MYOS_VOL_FILE          128  /* ... that lies in a file (myos_disc_ctl) */
#define MYOS_VOL_UDF           256  /* its file system: UDF ... */
#define MYOS_VOL_JOLIET        512  /* ... or ISO 9660 with Joliet's names; neither = ISO 9660 */
#define MYOS_VOL_UDF_NEW      1024  /* UDF 2.00 or newer (Windows says of it that it knows named streams) */
/* Discs.  MYOS_DISC_ATTACH: the file `what` (.iso, .cue / .bin, .mdf, .nrg) becomes a drive; | 'X' << 8 = that letter.  Returns the letter, or -1 and the reason in words in buf (English, for
 * gui_tr).  myos_unmount(letter) ends it; the same call lets a CD out of its drive.
 * MYOS_DISC_FILE: the file behind the letter `what`.  MYOS_DISC_DRIVE: the `what`-th CD drive: "D NAME", "- NAME" without a disc; -1 = no more.  MYOS_DISC_TRAY: what = drive | 0x100 to open it. */
#define MYOS_DISC_ATTACH 0
#define MYOS_DISC_FILE   1
#define MYOS_DISC_DRIVE  2
#define MYOS_DISC_TRAY   3
#define MYOS_DISC_OPEN   0x100
__declspec(dllimport) int myos_disc_ctl(uint32_t op, uintptr_t what, char *buf, uint32_t cap);
/* Shared folders of this machine (SMB server SMBSRV.EXE; "net share"): the text of
 * C:\MYOS\SHARES.CFG - lines "share|NAME|PATH|rw or ro[,enc]|ACCOUNTS|COMMENT" and
 * "option|signing=required", "option|encrypt=required".  op 0 reads it into buf (returns its
 * length), 1 writes buf (and starts the server when a share is listed), 2 = is the server
 * running.  Administrators only (-2 otherwise). */
/* May the caller - as the account it acts for, when a thread impersonates - do `rights` (Windows
 * file access bits: 1 read, 2 write, 0x10000 delete ...) to the file or folder?  0 yes, -1 no or
 * no such entry. */
__declspec(dllimport) int myos_path_access(const char *path, uint32_t rights);
/* which account is signed in without asking at start: its name, or "" for none.  Administrators only;
 * -4 for an account with a password (a password is always asked for), -3 no such account. */
__declspec(dllimport) int myos_user_autologon(const char *name);
/* substituted drives ("subst"): a free letter that names a folder.  op 0: the folder of `letter` as text
 * into buf (1 = there is one), 1: map `letter` to the folder in buf (0 ok, -1 the letter is in use,
 * -2 no such folder), 2: remove the mapping (0 / -1).  They live until the system stops. */
__declspec(dllimport) int myos_subst(int op, char letter, char *buf, uint32_t cap);

/* USB printers (kernel/printer.c).  index = n-th printer.  INFO fills a myos_printer_info_t (0, or -1 =
 * no such printer); OPEN takes the printer for the calling process (-2 = another process has it);
 * WRITE sends up to 64 KB of the job and returns the bytes the printer took (0 = nothing right now -
 * it prints, warms up or wants paper: ask again; < 0 = failed); READ returns what the printer sent
 * back (0 = nothing within half a second); CLOSE gives it back. */
#define MYOS_PRN_INFO   0
#define MYOS_PRN_OPEN   1
#define MYOS_PRN_WRITE  2
#define MYOS_PRN_READ   3
#define MYOS_PRN_CLOSE  4
#define MYOS_PRN_F_BACKCHANNEL 1
#define MYOS_PRN_F_BUSY        2
#define MYOS_PRN_F_STATUS      4
typedef struct {
    uint16_t vendor, product;
    uint32_t flags;
    uint32_t device;                /* a number of its own per attached device */
    uint8_t  port_status;           /* bit 5 paper empty, bit 4 selected, bit 3 no error */
    uint8_t  pad[3];
    char     device_id[1008];       /* IEEE 1284 device id: "MFG:HP;CMD:PJL,PCL,PDF,POSTSCRIPT;MDL:...;" */
} myos_printer_info_t;
__declspec(dllimport) int64_t myos_printer_ctl(int op, uint32_t index, void *buf, uint32_t len);

/* USB document scanners of Fujitsu / PFU / Ricoh (kernel/printer.c; SCAN.EXE speaks their protocol).  INFO: the
 * n-th scanner (0, or -1 = no such scanner); OPEN takes the n-th scanner and returns its handle (> 0; -2 = another
 * process has it).  With n = the handle: WRITE = one transfer of up to 64 KB, returns the bytes that went out
 * (within 5 s); READ | ms << 8 = one transfer of up to len bytes, waited for up to ms, returns the bytes and the bit
 * MYOS_SCN_MORE when the time ended it, not the scanner; -4 = unplugged.  CLOSE gives it back.  SEEN: the device
 * number of the n-th scanner, 0 = none - without a word to any device, for looking now and then. */
#define MYOS_SCN_INFO   0
#define MYOS_SCN_OPEN   1
#define MYOS_SCN_WRITE  2
#define MYOS_SCN_READ   3
#define MYOS_SCN_CLOSE  4
#define MYOS_SCN_SEEN   5
#define MYOS_SCN_F_BUSY 1
#define MYOS_SCN_MORE   0x80000000u
typedef struct {
    uint16_t vendor, product;
    uint32_t flags;
    uint32_t device;                /* a number of its own per attached device */
    char     name[116];             /* what the device calls itself */
} myos_scanner_info_t;
__declspec(dllimport) int64_t myos_scanner_ctl(uint32_t op, uint32_t n, void *buf, uint32_t len);
/* The sound of single programs.  op 0: the programs that have a sound stream or a setting of their own into e[value] (at most
 * 64) -> their number; op 1: the volume (value 0..100) of process pid's program; op 2: mute it (value 1) or not (0).
 * Where the sound comes out: op 3: the outputs there are (the card, USB, Bluetooth, monitors) into e[value]: pid = a number for
 * op 4, name, playing = the one in use; op 4: use output pid from now on, 0 = by itself again.
 * What is recorded: op 5: the inputs there are, like op 3; op 6: record from input pid from now on, 0 = by itself again. */
typedef struct {
    uint32_t pid;                       /* 0 = no stream right now */
    uint8_t  playing, muted, volume, peak;      /* playing: heard within the last 1.5 s */
    char     name[48], host[48];        /* the program's file; another program it belongs to ("" = none) */
} myos_mixer_entry_t;
__declspec(dllimport) int myos_mixer_ctl(int op, uint32_t pid, uint32_t value, myos_mixer_entry_t *e);
#define MYOS_SHARE_READ    0
#define MYOS_SHARE_WRITE   1
#define MYOS_SHARE_RUNNING 2
__declspec(dllimport) int myos_share_ctl(int op, char *buf, unsigned cap);
__declspec(dllimport) int myos_netuse(int op, myos_netuse_t *rq, char *buf, unsigned cap);   /* buf / cap: only for MYOS_NETUSE_SHARES, else 0 */

/* USB camera: op 0 info (uint32_t[131]: present, modes, streaming mode + 1, then width, height,
 * fps, mjpeg per mode), 1 start (arg = mode index), 2 stop, 3 frame (myos_camera_frame_t *:
 * returns the picture's length, 0 = no new one, -1 = not streaming / buffer too small) */
typedef struct { void *buf; uint32_t cap, seq; } myos_camera_frame_t;
#define MYOS_CAMERA_INFO 0
#define MYOS_CAMERA_START 1
#define MYOS_CAMERA_STOP 2
#define MYOS_CAMERA_FRAME 3
__declspec(dllimport) int myos_camera_ctl(int op, void *arg);
/* Bluetooth: op 0 = status text into buf, 1 = start the controller, 2 = search (text into buf),
 * 3 = pair device number `cap` of the last search, 4 = pairing progress text (returns 1 running,
 * 2 done, 3 failed), 6 = forget paired device number `cap`,
 * 7 = device list (myos_bt_dev_t records into buf, returns their number), 8 = search for 5 s in
 * the background, 9 = state (-1 no controller, 0 off, 1 on, 2 start failed; + 0x10 starting,
 * + 0x20 searching, + 0x40 pairing), 10 = switch the controller on in the background, 11 = switch it off;
 * both stay as they are over a restart (C:\MYOS\RADIO.CFG) */
/* the built-in display: op 0 = brightness in percent (-1 = cannot be set), op 1 = set it to value; op 18 = the interface's scale in percent the desktop counts with (0 = there is no
 * desktop; a value: the desktop itself tells it) */
/* files dragged between MyOS and the computer in whose window it runs (host_uapi.h); the desktop alone */
__declspec(dllimport) int64_t myos_host_ctl(int op, void *arg);
/* every processor that runs this program has finished its writes when this returns (FlushProcessWriteBuffers) */
__declspec(dllimport) int64_t myos_flush_writes(void);
__declspec(dllimport) int myos_display_ctl(int op, uint32_t value);
typedef struct {
    uint8_t kind;               /* 1 paired, 2 found by the search */
    uint8_t number;             /* for op 6 (paired) or op 3 (found) */
    uint8_t state;              /* paired: 0 not connected, 1 connecting, 2 connected, 3 paired with another adapter */
    uint8_t type;               /* bit 0 keyboard, bit 1 mouse; found: 1 keyboard, 2 mouse, 3 input device */
    int8_t rssi;
    uint8_t pad[3];
    char name[40];
} myos_bt_dev_t;
__declspec(dllimport) int myos_bt_ctl(int op, void *buf, uint32_t cap);
/* ACPI namespace: op 0 state text, 1 load (administrators), 2 present devices with a hardware id, 3 all device objects, 5 the computer (maker, model,
 * BIOS, memory modules), 6 a firmware table: buf starts with its index, answer = its length, 0 none under that index, -1 past the last (administrators) */
__declspec(dllimport) int myos_acpi_ctl(int op, void *buf, uint32_t cap);
/* Microphone, 48 kHz / 16 bit / stereo: op 0 open (0, -1 none, -2 in use), 1 close, 2 read (waits up to 200 ms), 3 present?, 4 gain in percent,
 * 5 state (bit 0 a program records, bit 1 muted), 6 mute (size 0 / 1) */
__declspec(dllimport) int myos_audio_capture(int op, void *buf, uint32_t size);
/* 0: the innermost job (its event) the process is in; an event: put the process into that job (0 / -1; a job may be nested in
 * the one the process is in already); an event | MYOS_JOB_QUERY: 1 when the process is in that job, 0 when not (pid 0: how
 * many processes are in it) */
#define MYOS_JOB_QUERY 0x40000000
__declspec(dllimport) int myos_process_job(uint32_t pid, int assign_event);
__declspec(dllimport) int64_t myos_token_sd_rights(int token, const void *sd, unsigned len, const void *mapping, uint32_t rights);
/* Close a handle-table handle (event, pipe, process, ...) of another process the caller may
 * debug: DuplicateHandle(..., DUPLICATE_CLOSE_SOURCE) with a foreign source.  0 / -1. */
__declspec(dllimport) int myos_handle_close_in_process(uint32_t pid, int handle);
/* Remote control (administrators): the screen as rows of width * bpp / 8 bytes (info = width, height, bpp,
 * bytes per row; returns the bytes needed), and input as if typed: kind 0 = set-1 scancode byte a,
 * kind 1 = mouse dx a, dy b, c = buttons | wheel << 8; kind 2 = pointer at a, b (0..65535 over the screen), c as before,
 * bit 16 of c = from a remote desktop client that draws the pointer itself. */
__declspec(dllimport) int myos_screen_capture(void *buf, uint32_t cap, uint32_t *info);
__declspec(dllimport) int myos_input_inject(int kind, int a, int b, int c);
/* the last finished frame, kept up to date in the caller's buffer (width * height * 4 bytes): only what changed
 * since io[0] (0 = everything) is copied.  Out: io[0] this frame, io[1] width | height << 32, io[2] x0 | y0 << 32,
 * io[3] x1 | y1 << 32 of the changed part.  1 = something new, 0 = nothing.  buf 0: only the size and io[2] = the number of
 * the last frame, after waiting at most cap milliseconds for one newer than io[0].  Administrators and the desktop's account. */
__declspec(dllimport) int myos_screen_changes(void *buf, uint64_t cap, uint64_t io[4]);
/* a part of the screen for every program of the signed-in account: at = x | y << 32, size = w | h << 32, 4 bytes per pixel; 0 = done, -2 = not allowed */
__declspec(dllimport) int myos_screen_read(void *buf, uint64_t row_bytes, uint64_t at, uint64_t size);
/* Remote Desktop server (RDPSRV.EXE): op 0 = bit 0 switched on, bit 1 running; 1 on, 2 off (administrators);
 * 0x100 | CURSOR_* = the window manager says which shape the pointer has, 3 = asks for it */
__declspec(dllimport) int myos_rdp_ctl(int op);
/* the remote help (ASSIST.EXE): op 0 = bit 0 a helper may come at any time, bit 1 the program for that runs, bit 2 one is connected now;
 * administrators: 1 = allow it with these 32 bytes, 2 = not any more, 3 = read them (0 done, -1 no, -2 not allowed); 4 / 5 = the calling thread
 * says that a helper has come / gone */
__declspec(dllimport) int myos_assist_ctl(int op, uint8_t key[32]);
/* input for the desktop.  1: kernel event arg (-1 none) is set whenever a key or the mouse does something (DESKTOP.EXE only);
 * 2: the oldest change of the mouse buttons not taken yet goes to arg, a myos_mouse_state_t (1 = there was one; DESKTOP.EXE
 * only); 3: the lock keys: 1 scroll, 2 num, 4 caps; 4: sets them (administrators); 5: reads KEYBOARD.CFG again (administrators);
 * 9: the keyboard layout: language << 16 | has AltGr << 12 | how many are chosen << 8 | its index; 10: the next of the chosen ones
 * (arg 1: the one before; DESKTOP.EXE only); 11: id and name of layout number index (arg: myos_keyboard_t *), -1 = no more;
 * 12: puts the pointer to arg = x | (uint64_t)y << 32; 13: keeps the pointer inside a rectangle (arg: int32_t[4], right and bottom
 * outside; 0 = free again) until the program ends or loses the keyboard; both refuse sandboxed programs (-2);
 * 15 (DESKTOP.EXE): the pointer has another picture, for the host of a virtual machine to show: a myos_under_pointer_t with width, height and the
 * point it points with in its four numbers, px premultiplied; 0 = none is to be seen.  1 = it shows it, 0 = not now, -1 = no such host */
typedef struct { uint32_t index; char id[8], name[36]; } myos_keyboard_t;
__declspec(dllimport) int myos_input_ctl(int op, uint64_t arg);
/* myos_input_ctl(14, this): the window manager, before each frame: what the pointer hides in it (w * h pixels, row by row); 0 = no pointer in it */
#define MYOS_UNDER_SIDE 128
typedef struct { int32_t x, y, w, h; uint32_t px[MYOS_UNDER_SIDE * MYOS_UNDER_SIDE]; } myos_under_pointer_t;
/* GPU (Intel Gen11): op + argument, see userland/gpu_uapi.h; negative = error */
__declspec(dllimport) int64_t myos_gpu_ctl(int op, uint64_t arg);
/* sampling profiler (administrators): op 1 start (arg = pid, 0 = all), op 2 stop + [PROF] top-`arg`
 * list on the serial log / C:\KERNEL.LOG, op 0 samples so far (-1 = off).  For the kernel's tests: 5 locks and 7 queues of waiters, damaged on
 * purpose (0 = fine), 6 / 9 how many of them had to be repaired since the start, 8 the next process gets the number arg or a greater one */
__declspec(dllimport) int64_t myos_prof_ctl(int op, uint64_t arg);
__declspec(dllimport) int myos_device_enum(uint32_t index, myos_device_info_t *info);   /* 0 = filled, -1 = past the last; index 0 rescans */
__declspec(dllimport) int myos_disk_enum(int index, myos_disk_info_t *info);      /* -1 past the last slot */
__declspec(dllimport) int myos_disk_read(uint32_t drive, uint64_t lba, uint32_t count, void *buf);        /* <= 128 sectors */
__declspec(dllimport) int myos_disk_write(uint32_t drive, uint64_t lba, uint32_t count, const void *buf); /* never the C: disk (-2) */
__declspec(dllimport) int myos_disk_flush(uint32_t drive);
__declspec(dllimport) int myos_disk_mount(char letter, uint32_t drive, uint64_t lba);   /* D:..Z: */
__declspec(dllimport) int myos_disk_unmount(char letter);
/* mounted NTFS volume + partition made smaller (C: too); new_sectors 0 = only info[0] smallest / info[1] present size in
 * sectors.  0, -1 no volume, -2 size not possible, -3 not possible for this volume, -4 administrators only, -5 disk error,
 * -6 Windows is hibernated on it, -7 a file cannot be moved, -8 busy.  Progress: myos_format_status */
__declspec(dllimport) int myos_volume_shrink(char letter, uint64_t new_sectors, uint64_t info[2]);
/* The other way: a volume and its partition over the free space behind it.  new_sectors 0: only info[0] = the biggest possible
 * size, info[1] = the size now (sectors); ~0 = as big as possible.  0 ok, -1 no such volume, -2 no free space or not this
 * size, -3 NTFS on a partitioned disk only, -4 administrators only, -5 write error. */
__declspec(dllimport) int myos_volume_extend(char letter, uint64_t new_sectors, uint64_t info[2]);
/* Who uses a file, a folder (anything below it) or a drive ("D:\\")?  One entry per process; returns their number, -1 for bad arguments. */
typedef struct { uint32_t pid, files, flags, pad; char file[240]; } myos_path_user_t;       /* file = one of its open files, or its program; "" for another account's process */
#define MYOS_PATH_USER_PROGRAM 1                /* its program file lies there */
__declspec(dllimport) int myos_path_users(const char *path, myos_path_user_t *out, int max);

/* WireGuard tunnels.  buf (at least 256 bytes) holds what the operation needs and gets what it answers, both text.
 * 0 the state, lines key=value: state=off|connecting|connected|silent (the other side does not answer), name, since and handshake (seconds ago),
 *   rx, tx, address, address6, dns, endpoint, all=1 (everything goes through it), count = how many connections there are
 * 1 the connections there are, a line each: "a|NAME" or "-|NAME" (a = connects at the start of the computer)
 * administrators (others: -2):  2 "NAME\nTEXT" takes a .conf file in, 3 "NAME" connect, 4 disconnect, 5 "NAME" remove, 6 "a|NAME" / "-|NAME",
 * 7 "NAME" what it says, without its secret keys, 8 a new pair of keys "PRIVATE PUBLIC"
 * 0 or the length of the answer; -1 = no, and buf says why (one English sentence) */
__declspec(dllimport) int myos_vpn_ctl(int op, char *buf, uint32_t cap);
/* Windows sessions: 1 = the user at the machine, 0 = services.  op 0: session of process arg (0 = the caller),
 * 1: the session token arg carries (-1 none), 2: give it session `value` (SYSTEM), 3: a token of the user signed
 * in to session arg (SYSTEM) */
__declspec(dllimport) int myos_session_ctl(int op, uint32_t arg, uint32_t value);
__declspec(dllimport) int myos_ntfs_grow(char letter, uint64_t new_total_sectors);      /* mounted NTFS volume -> partition size; 0 = extend the partition over the free space behind it (C: too): 0, -1 no volume, -2 no free space, -3 not possible, -4 administrators only, -5 write error */

/* ---- time zone / NTP (C:\MYOS\TIME.CFG, kernel/timecfg.c, 2026-11-09) ---------------- */
typedef struct {
    int64_t  unix_us_utc;      /* kernel clock, UTC */
    int32_t  utc_offset_min;   /* current local offset incl. DST */
    int32_t  std_offset_min;
    int32_t  dst, has_dst;
    int32_t  rtc_local;        /* the RTC holds local time */
    int32_t  ntp_enabled, ntp_synced;
    uint32_t sync_age_s;       /* 0xFFFFFFFF = never */
    char     zone[32];
    char     server[56];
    int32_t  rtc_ahead_min;    /* the computer's own clock against UTC at the start: the zone it stands in when it runs on local time; */
    int32_t  rtc_ahead_known;  /* known since somebody outside has told the time */
} myos_time_info_t;
__declspec(dllimport) int myos_time_info(myos_time_info_t *info);
__declspec(dllimport) int myos_time_reload(void);      /* administrators: re-read TIME.CFG and sync */
/* 0: is this an installed system (0), one that runs from a CD (1) or a stick (2) without being installed - what is changed is gone at the end?
 * 1: the CD comes out at the restart (administrators; the installer) */
__declspec(dllimport) int myos_live_ctl(int op);

/* Mailslots: one program reads, any number of others write, every write is one message.  Their ends are ends of named pipes for
 * myos_handle_wrap(MYOS_HANDLE_TYPE_NPIPE, ...), waits and closing (myos_npipe_info_t.read_mode is MYOS_NPIPE_READ_MAILSLOT).
 *   MAKE      what = name, len = longest message (0 = any), extra = patience: the reader's end; -2 = exists, -3 = lies below a mailslot
 *   OPEN      what = name: a writer's end; -1 = there is none of that name
 *   SEND      what = end, buf, len: the length; -2 the reader has gone, -5 too long, -6 too much lies there already
 *   TAKE      what = end, buf, len, extra = ms to wait (-1 = for ever): the length; -2 closed, -3 no room for it (it stays), -4 nothing came
 *   INFO      what = end, buf = myos_mailslot_info_t, len = its size: 0; -2 = the reader has gone
 *   PATIENCE  what = the reader's end, extra */
enum { MYOS_MAILSLOT_MAKE, MYOS_MAILSLOT_OPEN, MYOS_MAILSLOT_SEND, MYOS_MAILSLOT_TAKE, MYOS_MAILSLOT_INFO, MYOS_MAILSLOT_PATIENCE };
typedef struct {
    uint32_t longest, next, count, pad;     /* next: size of the next message, 0xFFFFFFFF = none */
    int64_t  patience;                      /* how long a read waits, as the maker said it (NtCreateMailslotFile) */
} myos_mailslot_info_t;
__declspec(dllimport) int64_t myos_mailslot(int op, uintptr_t what, void *buf, uint32_t len, int64_t extra);
/* myos_rtc_read() reports local time (zone from TIME.CFG); myos_timer_get_realtime_us() is UTC. */

#endif /* MYOS_H */
