/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Load configuration of an ARM64EC module built by wine/Makefile.
 *
 * The linker puts `_load_config_used` into the load-config data directory; its
 * CHPEMetadataPointer names the hybrid metadata (code map, redirection table, the
 * __os_arm64x_* pointers - `__chpe_metadata` in wine_src/libs/winecrt0/arm64ec.c).  Wine's
 * own build gets this structure from winebuild; ours is linked from plain objects. */
#ifdef __arm64ec__
extern char __chpe_metadata[];

struct myos_load_config {
    unsigned int   Size;                       /* 0x000 */
    unsigned char  pad0[0xc8 - 4];
    const void    *CHPEMetadataPointer;        /* 0x0c8 */
    unsigned char  pad1[0x140 - 0xd0];
};

const struct myos_load_config _load_config_used = {
    sizeof(struct myos_load_config), { 0 }, __chpe_metadata, { 0 }
};
#endif
