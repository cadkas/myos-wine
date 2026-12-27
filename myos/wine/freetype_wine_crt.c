/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/*
 * freetype_wine_crt.c — Self-contained CRT for Wine FreeType DLL
 *
 * Provides all C library functions FreeType needs without importing
 * from myos.dll. Uses direct SYSCALL instructions for memory allocation.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

/* ================================================================
 * Direct syscall helpers (same as myos_thunks.c)
 * ================================================================ */

#include "../kernel/syscall_abi.h"

enum myos_syscall_nr {
#define SYSCALL_ENTRY(id, name, handler) id,
#include "../kernel/syscall_list.h"
#undef SYSCALL_ENTRY
};

#if defined(__aarch64__)
/* MyOS ARM64 syscall ABI: tagged number in x16, args x0-x5, result x0 */
#define MYOS_SVC_INLINE(NAME) \
static inline long long NAME(int nr, long long a1, long long a2, long long a3, long long a4, long long a5, long long a6) \
{ \
    register long long x0 __asm__("x0") = a1; register long long x1 __asm__("x1") = a2; \
    register long long x2 __asm__("x2") = a3; register long long x3 __asm__("x3") = a4; \
    register long long x4 __asm__("x4") = a5; register long long x5 __asm__("x5") = a6; \
    register long long x16 __asm__("x16") = (long long)MYOS_SYSCALL_ENCODE(nr); \
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16) : "memory"); \
    return x0; \
}
MYOS_SVC_INLINE(ft_svc6)
static inline long long ft_syscall1(int nr, long long a1) { return ft_svc6(nr, a1, 0, 0, 0, 0, 0); }
static inline long long ft_syscall2(int nr, long long a1, long long a2) { return ft_svc6(nr, a1, a2, 0, 0, 0, 0); }
static inline long long ft_syscall3(int nr, long long a1, long long a2, long long a3) { return ft_svc6(nr, a1, a2, a3, 0, 0, 0); }
static inline long long ft_syscall4(int nr, long long a1, long long a2, long long a3, long long a4) { return ft_svc6(nr, a1, a2, a3, a4, 0, 0); }
#else
static inline long long ft_syscall1(int nr, long long a1)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc) : "rcx", "r11", "memory");
    return ret;
}

static inline long long ft_syscall2(int nr, long long a1, long long a2)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc), "d"(a2) : "rcx", "r11", "memory");
    return ret;
}

static inline long long ft_syscall3(int nr, long long a1, long long a2, long long a3)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    register long long r8 __asm__("r8") = a3;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc), "d"(a2), "r"(r8) : "rcx", "r11", "memory");
    return ret;
}

static inline long long ft_syscall4(int nr, long long a1, long long a2, long long a3, long long a4)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    register long long r8  __asm__("r8")  = a3;
    register long long r9  __asm__("r9")  = a4;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc), "d"(a2), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return ret;
}
#endif

/* ================================================================
 * Memory functions
 * ================================================================ */

/* glyph bitmaps, rasterizer buffers: the byte loops were slow (see myos_fastmem.h) */
#include "myos_fastmem.h"

void *memcpy(void *d, const void *s, size_t n) { return myos_fast_memmove(d, s, n); }
void *memmove(void *d, const void *s, size_t n) { return myos_fast_memmove(d, s, n); }
void *memset(void *d, int v, size_t n) { return myos_fast_memset(d, v, n); }
int memcmp(const void *a, const void *b, size_t n) { return myos_fast_memcmp(a, b, n); }

void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned char uc = (unsigned char)c;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == uc) return (void *)(p + i);
    }
    return (void *)0;
}

/* ================================================================
 * String functions
 * ================================================================ */

size_t strlen(const char *s)
{
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
        if (a[i] == '\0') return 0;
    }
    return 0;
}

char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++)) ;
    return r;
}

char *strncpy(char *d, const char *s, size_t n)
{
    char *r = d;
    while (n && (*d++ = *s++)) n--;
    while (n--) *d++ = '\0';
    return r;
}

char *strcat(char *d, const char *s)
{
    char *p = d;
    while (*p) p++;
    while ((*p++ = *s++)) ;
    return d;
}

char *strchr(const char *s, int c)
{
    char ch = (char)c;
    for (; *s; s++) {
        if (*s == ch) return (char *)s;
    }
    return ch == '\0' ? (char *)s : (char *)0;
}

char *strrchr(const char *s, int c)
{
    char ch = (char)c;
    const char *last = (const char *)0;
    for (; *s; s++) {
        if (*s == ch) last = s;
    }
    if (ch == '\0') return (char *)s;
    return (char *)last;
}

char *strstr(const char *h, const char *n)
{
    if (*n == '\0') return (char *)h;
    size_t nlen = strlen(n);
    for (; *h; h++) {
        if (*h == *n && strncmp(h, n, nlen) == 0)
            return (char *)h;
    }
    return (char *)0;
}

/* ================================================================
 * Heap allocator — bump allocator using mmap syscall
 * ================================================================ */

/*
 * Allocator: size-class free lists on top of 8 MB arenas, large blocks via
 * their own mmap.  FreeType allocates and frees per glyph (FT_New_Size,
 * outlines, hinting scratch), and dwrite/win32u render tens of thousands of
 * glyphs per process, so a bump allocator without free() grows without bound.
 * All entry points take one spinlock: FreeType is called from several
 * threads at once (win32u text, dwrite's font loader, the main thread).
 */
#define ARENA_SIZE   (8 * 1024 * 1024)
#define MMAP_PROT_RW 0x3   /* PROT_READ | PROT_WRITE */
#define MMAP_FLAGS   0x22  /* MAP_PRIVATE | MAP_ANONYMOUS */
#define FT_NUM_CLASSES 17               /* 16 B .. 1 MB */
#define FT_LARGE_CLASS 0xFF
#define FT_BLOCK_MAGIC 0x46544d41u      /* "FTMA" */

typedef struct {
    uint32_t cls;      /* size class or FT_LARGE_CLASS */
    uint32_t magic;
    size_t   size;     /* usable bytes for cls; mapped bytes for large */
} ft_block_hdr_t;     /* 16 bytes */

static char  *ft_arena_base;
static size_t ft_arena_used;
static size_t ft_arena_cap;
static void  *ft_free_list[FT_NUM_CLASSES];
static volatile int ft_alloc_lock;

static void ft_lock(void)
{
    while (__sync_lock_test_and_set(&ft_alloc_lock, 1))
        ft_syscall1(NR_TASK_YIELD, 0);
}

static void ft_unlock(void)
{
    __sync_lock_release(&ft_alloc_lock);
}

static void *ft_map(size_t bytes)
{
    void *p = (void *)(uintptr_t)ft_syscall4(NR_MMAP, 0, (long long)bytes, MMAP_PROT_RW, MMAP_FLAGS);
    if (!p || (uintptr_t)p >= 0xFFFFFFFFF0000000ULL) return (void *)0;
    return p;
}

static int ft_class_for(size_t size, size_t *class_size)
{
    size_t cs = 16;
    int c = 0;
    while (cs < size) { cs <<= 1; c++; }
    *class_size = cs;
    return c;
}

static void *ft_malloc_locked(size_t size)
{
    size_t cs;
    int c;
    ft_block_hdr_t *h;

    if (size == 0) size = 1;
    c = ft_class_for(size, &cs);

    if (c >= FT_NUM_CLASSES) {
        size_t total = (sizeof(*h) + size + 0xFFF) & ~(size_t)0xFFF;
        h = (ft_block_hdr_t *)ft_map(total);
        if (!h) return (void *)0;
        h->cls = FT_LARGE_CLASS;
        h->magic = FT_BLOCK_MAGIC;
        h->size = total;
        return (char *)h + sizeof(*h);
    }

    if (ft_free_list[c]) {
        void *p = ft_free_list[c];
        ft_free_list[c] = *(void **)p;
        h = (ft_block_hdr_t *)((char *)p - sizeof(*h));
        h->magic = FT_BLOCK_MAGIC;
        return p;
    }

    if (!ft_arena_base || ft_arena_used + sizeof(*h) + cs > ft_arena_cap) {
        /* The unused tail of the old arena is abandoned (at most one class size). */
        char *a = (char *)ft_map(ARENA_SIZE);
        if (!a) return (void *)0;
        ft_arena_base = a;
        ft_arena_used = 0;
        ft_arena_cap = ARENA_SIZE;
    }
    h = (ft_block_hdr_t *)(ft_arena_base + ft_arena_used);
    ft_arena_used += sizeof(*h) + cs;
    h->cls = (uint32_t)c;
    h->magic = FT_BLOCK_MAGIC;
    h->size = cs;
    return (char *)h + sizeof(*h);
}

static void ft_free_locked(void *ptr)
{
    ft_block_hdr_t *h;
    if (!ptr) return;
    h = (ft_block_hdr_t *)((char *)ptr - sizeof(*h));
    if (h->magic != FT_BLOCK_MAGIC) return;      /* not ours or double free */
    h->magic = 0;
    if (h->cls == FT_LARGE_CLASS) {
        ft_syscall2(NR_MUNMAP, (long long)(uintptr_t)h, (long long)h->size);
        return;
    }
    if (h->cls >= FT_NUM_CLASSES) return;
    *(void **)ptr = ft_free_list[h->cls];
    ft_free_list[h->cls] = ptr;
}

void *malloc(size_t size)
{
    void *p;
    ft_lock();
    p = ft_malloc_locked(size);
    ft_unlock();
    return p;
}

void free(void *ptr)
{
    if (!ptr) return;
    ft_lock();
    ft_free_locked(ptr);
    ft_unlock();
}

void *calloc(size_t nmemb, size_t size)
{
    size_t total = nmemb * size;
    void *p;
    if (size && total / size != nmemb) return (void *)0;
    p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size)
{
    ft_block_hdr_t *h;
    size_t old_usable;
    void *newp;

    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return (void *)0; }
    h = (ft_block_hdr_t *)((char *)ptr - sizeof(*h));
    if (h->magic != FT_BLOCK_MAGIC) return (void *)0;
    old_usable = (h->cls == FT_LARGE_CLASS) ? h->size - sizeof(*h) : h->size;
    if (size <= old_usable && h->cls != FT_LARGE_CLASS) return ptr;
    newp = malloc(size);
    if (newp) {
        memcpy(newp, ptr, old_usable < size ? old_usable : size);
        free(ptr);
    }
    return newp;
}

/* Forward declarations for debug prints in fopen */
static void ft_print(const char *s);
int snprintf(char *buf, size_t size, const char *fmt, ...);

/* ================================================================
 * File I/O — stdio functions using MyOS syscalls
 * FILE is typedef int in sysinclude/stdio.h, so FILE* = int*
 * We store the fd in the int pointed to.
 * ================================================================ */

#define FT_MAX_FILES 32
static int ft_file_fds[FT_MAX_FILES];
static int ft_files_init = 0;

int *fopen(const char *path, const char *mode)
{
    if (!ft_files_init) {
        for (int i = 0; i < FT_MAX_FILES; i++) ft_file_fds[i] = -1;
        ft_files_init = 1;
    }

    int m = 0; /* read */
    if (mode && mode[0] == 'w') m = 1;

    int fd = (int)ft_syscall2(NR_FOPEN, (long long)(uintptr_t)path, (long long)m);
    if (fd < 0) return (int *)0;

    for (int i = 0; i < FT_MAX_FILES; i++) {
        if (ft_file_fds[i] == -1) {
            ft_file_fds[i] = fd;
            return &ft_file_fds[i];
        }
    }

    ft_syscall1(NR_FCLOSE, (long long)fd);
    return (int *)0;
}

int fclose(int *stream)
{
    if (!stream) return -1;
    int fd = *stream;
    if (fd < 0) return -1;
    int ret = (int)ft_syscall1(NR_FCLOSE, (long long)fd);
    *stream = -1;
    return ret;
}

size_t fread(void *ptr, size_t size, size_t nmemb, int *stream)
{
    if (!stream || !ptr || size == 0 || nmemb == 0) return 0;
    int fd = *stream;
    if (fd < 0) return 0;

    size_t total = size * nmemb;
    int ret = (int)ft_syscall3(NR_FREAD, (long long)fd,
                                (long long)(uintptr_t)ptr, (long long)total);
    if (ret <= 0) return 0;
    return (size_t)ret / size;
}

int fseek(int *stream, long offset, int whence)
{
    if (!stream) return -1;
    int fd = *stream;
    if (fd < 0) return -1;
    return (int)ft_syscall3(NR_FSEEK, (long long)fd,
                             (long long)offset, (long long)whence);
}

long ftell(int *stream)
{
    if (!stream) return -1;
    int fd = *stream;
    if (fd < 0) return -1;
    return (long)ft_syscall1(NR_FTELL, (long long)fd);
}

/* fprintf is defined after vfprintf below */

/* ================================================================
 * stdlib: qsort, strtol, getenv, exit, abs
 * ================================================================ */

void qsort(void *base, size_t nmemb, size_t size,
            int (*compar)(const void *, const void *))
{
    unsigned char *arr = (unsigned char *)base;
    unsigned char tmp[256];
    if (nmemb <= 1 || size == 0 || size > sizeof(tmp)) return;

    size_t gaps[] = {701, 301, 132, 57, 23, 10, 4, 1};
    for (int gi = 0; gi < 8; gi++) {
        size_t gap = gaps[gi];
        if (gap >= nmemb) continue;
        for (size_t i = gap; i < nmemb; i++) {
            memcpy(tmp, arr + i * size, size);
            size_t j = i;
            while (j >= gap && compar(arr + (j - gap) * size, tmp) > 0) {
                memcpy(arr + j * size, arr + (j - gap) * size, size);
                j -= gap;
            }
            memcpy(arr + j * size, tmp, size);
        }
    }
}

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }

long strtol(const char *nptr, char **endptr, int base)
{
    const char *s = nptr;
    int neg = 0;
    while (*s == ' ' || (*s >= '\t' && *s <= '\r')) s++;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;

    if (base == 0) {
        if (*s == '0') {
            s++;
            if (*s == 'x' || *s == 'X') { base = 16; s++; }
            else base = 8;
        } else base = 10;
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }

    const char *start = s;
    unsigned long result = 0;
    while (*s) {
        int digit;
        if (*s >= '0' && *s <= '9') digit = *s - '0';
        else if (*s >= 'A' && *s <= 'Z') digit = *s - 'A' + 10;
        else if (*s >= 'a' && *s <= 'z') digit = *s - 'a' + 10;
        else break;
        if (digit >= base) break;
        result = result * (unsigned long)base + (unsigned long)digit;
        s++;
    }
    if (endptr) *endptr = (char *)(s == start ? nptr : s);
    return neg ? -(long)result : (long)result;
}

char *getenv(const char *name)
{
    (void)name;
    return (char *)0;
}

void exit(int status)
{
    ft_syscall1(NR_EXIT, (long long)status);
    for (;;) {}
}

/* ================================================================
 * stdio: snprintf, vsnprintf, vfprintf, stderr
 * ================================================================ */

static int _ft_stderr;
int *stderr = &_ft_stderr;

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    size_t pos = 0;
    int total = 0;
    if (size == 0) buf = (char *)0;

    #define PUTC(ch) do { \
        if (buf && pos < size - 1) buf[pos] = (ch); \
        pos++; total++; \
    } while (0)

    while (*fmt) {
        if (*fmt != '%') { PUTC(*fmt); fmt++; continue; }
        fmt++;

        int zero_pad = 0, left_align = 0;
        while (*fmt == '0' || *fmt == '-') {
            if (*fmt == '0') zero_pad = 1;
            if (*fmt == '-') left_align = 1;
            fmt++;
        }
        if (left_align) zero_pad = 0;

        int width = 0;
        if (*fmt == '*') { width = va_arg(ap, int); if (width < 0) { left_align = 1; width = -width; } fmt++; }
        else { while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; } }

        int has_prec = 0, prec = 0;
        if (*fmt == '.') {
            has_prec = 1; fmt++;
            if (*fmt == '*') { prec = va_arg(ap, int); if (prec < 0) { has_prec = 0; prec = 0; } fmt++; }
            else { while (*fmt >= '0' && *fmt <= '9') { prec = prec * 10 + (*fmt - '0'); fmt++; } }
        }

        int is_long = 0;
        if (*fmt == 'l') { is_long = 1; fmt++; }

        switch (*fmt) {
            case '%': PUTC('%'); break;
            case 'c': { int ch = va_arg(ap, int); PUTC((char)ch); break; }
            case 's': {
                const char *s = va_arg(ap, const char *);
                if (!s) s = "(null)";
                size_t slen = strlen(s);
                if (has_prec && (size_t)prec < slen) slen = (size_t)prec;
                if (!left_align) for (size_t i = slen; (int)i < width; i++) PUTC(' ');
                for (size_t i = 0; i < slen; i++) PUTC(s[i]);
                if (left_align) for (size_t i = slen; (int)i < width; i++) PUTC(' ');
                break;
            }
            case 'd': case 'i': {
                long val = is_long ? va_arg(ap, long) : (long)va_arg(ap, int);
                int neg2 = 0; unsigned long uv;
                if (val < 0) { neg2 = 1; uv = (unsigned long)(-val); } else uv = (unsigned long)val;
                char digs[24]; int dlen = 0;
                if (uv == 0) digs[dlen++] = '0';
                else while (uv > 0) { digs[dlen++] = '0' + (int)(uv % 10); uv /= 10; }
                int nlen = dlen + neg2;
                if (!left_align && !zero_pad) for (int i = nlen; i < width; i++) PUTC(' ');
                if (neg2) PUTC('-');
                if (!left_align && zero_pad) for (int i = nlen; i < width; i++) PUTC('0');
                for (int i = dlen - 1; i >= 0; i--) PUTC(digs[i]);
                if (left_align) for (int i = nlen; i < width; i++) PUTC(' ');
                break;
            }
            case 'u': {
                unsigned long val = is_long ? va_arg(ap, unsigned long) : (unsigned long)va_arg(ap, unsigned int);
                char digs[24]; int dlen = 0;
                if (val == 0) digs[dlen++] = '0';
                else while (val > 0) { digs[dlen++] = '0' + (int)(val % 10); val /= 10; }
                if (!left_align && !zero_pad) for (int i = dlen; i < width; i++) PUTC(' ');
                if (!left_align && zero_pad) for (int i = dlen; i < width; i++) PUTC('0');
                for (int i = dlen - 1; i >= 0; i--) PUTC(digs[i]);
                if (left_align) for (int i = dlen; i < width; i++) PUTC(' ');
                break;
            }
            case 'x': case 'X': {
                unsigned long val = is_long ? va_arg(ap, unsigned long) : (unsigned long)va_arg(ap, unsigned int);
                const char *hx = (*fmt == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
                char digs[24]; int dlen = 0;
                if (val == 0) digs[dlen++] = '0';
                else while (val > 0) { digs[dlen++] = hx[val & 0xF]; val >>= 4; }
                if (!left_align && !zero_pad) for (int i = dlen; i < width; i++) PUTC(' ');
                if (!left_align && zero_pad) for (int i = dlen; i < width; i++) PUTC('0');
                for (int i = dlen - 1; i >= 0; i--) PUTC(digs[i]);
                if (left_align) for (int i = dlen; i < width; i++) PUTC(' ');
                break;
            }
            case 'p': {
                void *ptr = va_arg(ap, void *);
                unsigned long val = (unsigned long)(uintptr_t)ptr;
                PUTC('0'); PUTC('x');
                char digs[24]; int dlen = 0;
                if (val == 0) digs[dlen++] = '0';
                else while (val > 0) { digs[dlen++] = "0123456789abcdef"[val & 0xF]; val >>= 4; }
                for (int i = dlen - 1; i >= 0; i--) PUTC(digs[i]);
                break;
            }
            case '\0': goto done;
            default: PUTC('%'); PUTC(*fmt); break;
        }
        fmt++;
    }
done:
    if (buf && size > 0) buf[pos < size ? pos : size - 1] = '\0';
    return total;
    #undef PUTC
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return ret;
}

static void ft_print(const char *s)
{
    ft_syscall1(NR_PRINT, (long long)(uintptr_t)s);
}

int vfprintf(int *f, const char *fmt, va_list ap)
{
    (void)f;
    char buf[256];
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    if (n > 0) ft_print(buf);
    return n;
}

int fprintf(int *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vfprintf(f, fmt, ap);
    va_end(ap);
    return ret;
}
