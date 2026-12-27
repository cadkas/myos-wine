/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef _STRING_H_SHIM
#define _STRING_H_SHIM

#include <stddef.h>
#include <stdint.h>

size_t strlen(const char *str);
int    strcmp(const char *s1, const char *s2);
int    strncmp(const char *s1, const char *s2, size_t n);
char  *strcpy(char *dest, const char *src);
char  *strncpy(char *dest, const char *src, size_t n);
void  *memcpy(void *dest, const void *src, size_t n);
void  *memmove(void *dest, const void *src, size_t n);
void  *memset(void *dest, int val, size_t n);
int    memcmp(const void *s1, const void *s2, size_t n);
char  *strchr(const char *s, int c);

/* time() stub needed by BearSSL */
typedef long long time_t;
time_t time(time_t *t);

#endif
