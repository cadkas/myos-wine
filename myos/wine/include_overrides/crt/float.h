/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* float.h — Minimal float.h for Wine win32u on MyOS */
#ifndef _WINE_CRT_FLOAT_H
#define _WINE_CRT_FLOAT_H

#define FLT_RADIX       2
#define FLT_MANT_DIG    24
#define FLT_DIG         6
#define FLT_MIN_EXP     (-125)
#define FLT_MIN_10_EXP  (-37)
#define FLT_MAX_EXP     128
#define FLT_MAX_10_EXP  38
#define FLT_MAX         3.40282347e+38F
#define FLT_MIN         1.17549435e-38F
#define FLT_EPSILON     1.19209290e-07F

#define DBL_MANT_DIG    53
#define DBL_DIG         15
#define DBL_MIN_EXP     (-1021)
#define DBL_MIN_10_EXP  (-307)
#define DBL_MAX_EXP     1024
#define DBL_MAX_10_EXP  308
#define DBL_MAX         1.7976931348623157e+308
#define DBL_MIN         2.2250738585072014e-308
#define DBL_EPSILON     2.2204460492503131e-16

#define LDBL_MANT_DIG   DBL_MANT_DIG
#define LDBL_DIG        DBL_DIG
#define LDBL_MIN_EXP    DBL_MIN_EXP
#define LDBL_MAX_EXP    DBL_MAX_EXP
#define LDBL_MAX        DBL_MAX
#define LDBL_MIN        DBL_MIN
#define LDBL_EPSILON    DBL_EPSILON

/* MSVC-style control words */
#define _MCW_EM         0x0008001f
#define _MCW_IC         0x00040000
#define _MCW_RC         0x00000300
#define _MCW_PC         0x00030000
#define _MCW_DN         0x03000000

#define _EM_INVALID     0x00000010
#define _EM_DENORMAL    0x00080000
#define _EM_ZERODIVIDE  0x00000008
#define _EM_OVERFLOW    0x00000004
#define _EM_UNDERFLOW   0x00000002
#define _EM_INEXACT     0x00000001

#define _RC_NEAR        0x00000000
#define _RC_DOWN        0x00000100
#define _RC_UP          0x00000200
#define _RC_CHOP        0x00000300

#define _PC_53          0x00010000
#define _PC_64          0x00000000
#define _PC_24          0x00020000

#define _DN_SAVE        0x00000000
#define _DN_FLUSH       0x01000000

#endif /* _WINE_CRT_FLOAT_H */
