/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * BearSSL configuration for the ntdll_myos schannel backend
 * (x86_64 MinGW cross-compile, -ffreestanding, no OS services).
 */
#ifndef BEARSSL_NTDLL_CONFIG_H
#define BEARSSL_NTDLL_CONFIG_H

/* 64-bit build: use the 64-bit big-integer code (unsigned __int128 via GCC). */
#define BR_64             1

/* No OS entropy / time sources: entropy is injected explicitly, and X.509
 * validation is delegated to crypt32 (no date checks inside BearSSL). */
#define BR_USE_URANDOM    0
#define BR_USE_WIN32_RAND 0
#define BR_USE_UNIX_TIME  0
#define BR_USE_WIN32_TIME 0

/* Portable implementations only (the kernel saves SSE state with FXSAVE,
 * but keep the code path identical to tls.dll for predictability). */
#define BR_AES_X86NI      0
#define BR_SSE2           0
#define BR_POWER8         0
#define BR_ARM_CORTEXM    0
#define BR_RDRAND         0
#define BR_ARMEL          0

#endif /* BEARSSL_NTDLL_CONFIG_H */
