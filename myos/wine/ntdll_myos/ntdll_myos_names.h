/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Names on their way between Windows programs and the kernel: files, objects, pipes, mailslots.  Needs WCHAR. */
#ifndef NTDLL_MYOS_NAMES_H
#define NTDLL_MYOS_NAMES_H

/* File names: Windows programs use UTF-16, the kernel UTF-8.  (Every character above 127 used to
 * become '?' on the way in and every byte one WCHAR on the way out: a Windows program could not
 * create, open or list a name with an umlaut or any other non-ASCII character - Visual Studio's
 * installer stopped at "File(Glob <U+2026>).tmSnippet".) */
static inline int myos_wide_to_utf8(const WCHAR *src, int n, char *dst, int cap)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        unsigned int c = src[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && src[i + 1] >= 0xDC00 && src[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (src[i + 1] - 0xDC00);
            i++;
        }
        if (c < 0x80) { if (k + 1 > cap) break; dst[k++] = (char)c; }
        else if (c < 0x800) { if (k + 2 > cap) break; dst[k++] = (char)(0xC0 | (c >> 6)); dst[k++] = (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { if (k + 3 > cap) break; dst[k++] = (char)(0xE0 | (c >> 12)); dst[k++] = (char)(0x80 | ((c >> 6) & 0x3F)); dst[k++] = (char)(0x80 | (c & 0x3F)); }
        else { if (k + 4 > cap) break; dst[k++] = (char)(0xF0 | (c >> 18)); dst[k++] = (char)(0x80 | ((c >> 12) & 0x3F)); dst[k++] = (char)(0x80 | ((c >> 6) & 0x3F)); dst[k++] = (char)(0x80 | (c & 0x3F)); }
    }
    return k;
}

/* A name for the kernel: UTF-8, at most max - 1 bytes.  One that is too long keeps its beginning and gets a sum over all of it (any_case: over
 * its capitals, for names that are compared without regard to them).  Returns its length. */
static inline int myos_name_text(const WCHAR *s, int n, char *out, int max, int any_case)
{
    unsigned long long sum = 14695981039346656037ull;
    int k = n > 0 ? myos_wide_to_utf8(s, n, out, max - 1) : 0;
    out[k] = 0;
    if (k < max - 4) return k;                                          /* (it was not cut) */
    for (int i = 0; i < n; i++) {
        WCHAR c = s[i];
        if (any_case && c >= 'a' && c <= 'z') c -= 32;
        sum = (sum ^ c) * 1099511628211ull;
    }
    k = max - 18;
    while (k > 0 && ((unsigned char)out[k] & 0xC0) == 0x80) k--;
    out[k++] = '~';
    for (int i = 0; i < 16; i++) out[k++] = "0123456789abcdef"[(sum >> (60 - 4 * i)) & 15];
    out[k] = 0;
    return k;
}

/* The last part of the name a Windows program gives an event, a mutex, a section ..., as the kernel keeps it: UTF-8, at most max - 1 bytes.  Only a backslash separates: a slash is a
 * letter like any other, and so are capitals and letters beyond ASCII (probe build/apptest/apps/objnames.c; Opera's setup has a mutex OperaInstaller/One/C:/x/Opera and an event
 * OperaInstaller/Two/C:/x/Opera: both had been "Opera").  A name that is too long keeps its beginning and gets a sum over all of it. */
static inline int myos_object_leaf(const WCHAR *s, int n, char *out, int max)
{
    int from = 0;
    for (int i = 0; i < n; i++) {
        if (!s[i]) { n = i; break; }
        if (s[i] == '\\' && i + 1 < n && s[i + 1]) from = i + 1;
    }
    return myos_name_text(s + from, n - from, out, max, 0);
}

/* how many letters of s `word` (small ones) takes at its beginning, 0 = something else stands there */
static inline int myos_name_begins(const WCHAR *s, int n, const char *word)
{
    int i = 0;
    for (; word[i]; i++) {
        WCHAR c = i < n ? s[i] : 0;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c != (WCHAR)(unsigned char)word[i]) return 0;
    }
    return i;
}

/* Where in s stands what is behind a device: \??\pipe\NAME, \Device\NamedPipe\NAME ("pipe", "\\device\\namedpipe").  -1 = another one. */
static inline int myos_device_rest(const WCHAR *s, int n, const char *link, const char *device)
{
    int k = myos_name_begins(s, n, "\\??\\"), l;
    if (!k) k = myos_name_begins(s, n, "\\dosdevices\\");
    if (!k) k = myos_name_begins(s, n, "\\global??\\");
    if ((l = myos_name_begins(s + k, n - k, link)) && k + l < n && s[k + l] == '\\') return k + l + 1;
    if (k && (l = myos_name_begins(s + k, n - k, "globalroot"))) k += l; else k = 0;
    if (!(l = myos_name_begins(s + k, n - k, device))) return -1;
    return k + l == n ? n : s[k + l] == '\\' ? k + l + 1 : -1;
}

/* The name of a pipe as the kernel knows it (`relative`: it was given relative to the device of the pipes).  Its length, 0 = none, -1 = no pipe's. */
static inline int myos_pipe_name(int relative, const WCHAR *s, int n, char *out, int max)
{
    int from = relative ? (n > 0 && s[0] == '\\') : myos_device_rest(s, n, "pipe", "\\device\\namedpipe");
    return from < 0 ? -1 : myos_name_text(s + from, n - from, out, max, 1);
}

/* UTF-8 -> UTF-16; a byte that is not part of a valid sequence counts as Latin-1 (old names).
 * dst may be NULL (count only).  Returns the number of WCHARs. */
static inline int myos_utf8_to_wide(const char *src, int n, WCHAR *dst, int cap)
{
    const unsigned char *u = (const unsigned char *)src;
    int k = 0;
    for (int i = 0; i < n; ) {
        unsigned int c = u[i];
        int len = 1;
        if (c >= 0xC2 && c < 0xE0 && i + 1 < n && (u[i + 1] & 0xC0) == 0x80) {
            c = ((c & 0x1F) << 6) | (u[i + 1] & 0x3F); len = 2;
        } else if (c >= 0xE0 && c < 0xF0 && i + 2 < n && (u[i + 1] & 0xC0) == 0x80 && (u[i + 2] & 0xC0) == 0x80) {
            unsigned int v = ((c & 0x0F) << 12) | ((u[i + 1] & 0x3F) << 6) | (u[i + 2] & 0x3F);
            if (v >= 0x800 && !(v >= 0xD800 && v < 0xE000)) { c = v; len = 3; }
        } else if (c >= 0xF0 && c < 0xF5 && i + 3 < n && (u[i + 1] & 0xC0) == 0x80 && (u[i + 2] & 0xC0) == 0x80 && (u[i + 3] & 0xC0) == 0x80) {
            unsigned int v = ((c & 0x07) << 18) | ((u[i + 1] & 0x3F) << 12) | ((u[i + 2] & 0x3F) << 6) | (u[i + 3] & 0x3F);
            if (v >= 0x10000 && v < 0x110000) { c = v; len = 4; }
        }
        i += len;
        if (c >= 0x10000) {
            if (dst) { if (k + 2 > cap) break; dst[k] = (WCHAR)(0xD800 + ((c - 0x10000) >> 10)); dst[k + 1] = (WCHAR)(0xDC00 + ((c - 0x10000) & 0x3FF)); }
            k += 2;
        } else {
            if (dst) { if (k + 1 > cap) break; dst[k] = (WCHAR)c; }
            k++;
        }
    }
    return k;
}

#endif
