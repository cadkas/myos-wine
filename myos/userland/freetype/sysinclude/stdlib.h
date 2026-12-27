/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef _STDLIB_H_SHIM
#define _STDLIB_H_SHIM

#include <stddef.h>

void  *malloc(size_t size);
void  *calloc(size_t nmemb, size_t size);
void  *realloc(void *ptr, size_t size);
void   free(void *ptr);
long   strtol(const char *nptr, char **endptr, int base);
void   qsort(void *base, size_t nmemb, size_t size,
              int (*compar)(const void *, const void *));
char  *getenv(const char *name);
void   exit(int status);

#define EXIT_FAILURE 1
#define EXIT_SUCCESS 0

static inline int abs(int x) { return x < 0 ? -x : x; }

#endif
