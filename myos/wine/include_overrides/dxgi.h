/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef MYOS_INCLUDE_OVERRIDE_DXGI_H
#define MYOS_INCLUDE_OVERRIDE_DXGI_H

#include <windef.h>

typedef enum DXGI_FORMAT
{
    DXGI_FORMAT_UNKNOWN = 0,
    DXGI_FORMAT_FORCE_UINT = 0xffffffffu
} DXGI_FORMAT;

typedef struct DXGI_SAMPLE_DESC
{
    UINT Count;
    UINT Quality;
} DXGI_SAMPLE_DESC;

#endif /* MYOS_INCLUDE_OVERRIDE_DXGI_H */
