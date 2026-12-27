/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal ctype.h for compiling Wine ntdll PE sources.
 * Declarations only — no macros that conflict with Wine's functions. */
#ifndef _WINE_CRT_CTYPE_H
#define _WINE_CRT_CTYPE_H

/* Function declarations — Wine provides implementations */
int isalnum(int);
int isalpha(int);
int iscntrl(int);
int isdigit(int);
int isgraph(int);
int islower(int);
int isprint(int);
int ispunct(int);
int isspace(int);
int isupper(int);
int isxdigit(int);
int tolower(int);
int toupper(int);

/* Wide char functions — declared, Wine provides bodies */
int iswalnum(unsigned short);
int iswalpha(unsigned short);
int iswcntrl(unsigned short);
int iswdigit(unsigned short);
int iswgraph(unsigned short);
int iswlower(unsigned short);
int iswprint(unsigned short);
int iswpunct(unsigned short);
int iswspace(unsigned short);
int iswupper(unsigned short);
int iswxdigit(unsigned short);
unsigned short towlower(unsigned short);
unsigned short towupper(unsigned short);

/* No __isascii macro — let Wine define it as a function */

#endif /* _WINE_CRT_CTYPE_H */
