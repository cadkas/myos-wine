/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* dirent.h - minimal MyOS POSIX dirent facade */
#ifndef _DIRENT_H
#define _DIRENT_H

struct dirent {
    long d_ino;
    unsigned short d_reclen;
    unsigned short d_namlen;
    char d_name[256];
};

typedef struct {
    struct dirent dd_dir;
    long long dd_handle;
    int dd_stat;
    char dd_name[1];
} DIR;

DIR *opendir(const char *name);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);
void rewinddir(DIR *d);
long telldir(DIR *d);
void seekdir(DIR *d, long pos);

#endif
