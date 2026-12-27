/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef MYOS_WINE_STARTUP_LOG_H
#define MYOS_WINE_STARTUP_LOG_H

#include <stdint.h>

#ifndef WINE_STARTUP_LOG_COMPONENT
#define WINE_STARTUP_LOG_COMPONENT "WIN32U"
#endif
#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif
#ifndef MYOS_WINE_STARTUP_LOG
#define MYOS_WINE_STARTUP_LOG 0
#endif
#ifndef MYOS_WINE_STARTUP_LOG_ALL
#define MYOS_WINE_STARTUP_LOG_ALL 0
#endif
#ifndef MYOS_WINE_STARTUP_LOG_SLOW_MS
#define MYOS_WINE_STARTUP_LOG_SLOW_MS 1000
#endif

__declspec(dllimport) const char *myos_getenv(const char *key);
__declspec(dllimport) uint64_t myos_timer_get_monotonic_us(void);
__declspec(dllimport) int myos_print(const char *str);

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);

static uint64_t wine_startup_log_kuser_time_100ns(void)
{
    volatile unsigned char *page = (volatile unsigned char *)(uintptr_t)0x7ffe0000ULL;
    int32_t high1, high2;
    uint32_t low;

    do {
        high1 = *(volatile int32_t *)(page + 0x00c);
        low = *(volatile uint32_t *)(page + 0x008);
        high2 = *(volatile int32_t *)(page + 0x010);
    } while (high1 != high2);

    return ((uint64_t)(uint32_t)high1 << 32) | low;
}

static uint64_t wine_startup_log_now_us(void)
{
    uint64_t now_100ns = wine_startup_log_kuser_time_100ns();

    if (!now_100ns) return myos_timer_get_monotonic_us();
    return now_100ns / 10ULL;
}

static int wine_startup_log_state = -1;
static int wine_startup_log_all = 0;
static uint64_t wine_startup_log_slow_us = (uint64_t)MYOS_WINE_STARTUP_LOG_SLOW_MS * 1000ULL;
static uint64_t wine_startup_log_start_us;
static uint64_t wine_startup_log_last_us;

static int wine_startup_log_flag_enabled(const char *value)
{
    return value && value[0] && value[0] != '0' &&
           value[0] != 'n' && value[0] != 'N';
}

static unsigned int wine_startup_log_parse_uint(const char *value, unsigned int fallback)
{
    unsigned int out = 0;

    if (!value || !value[0]) return fallback;
    while (*value >= '0' && *value <= '9')
    {
        unsigned int digit = (unsigned int)(*value - '0');
        if (out > 429496729U) return fallback;
        out = out * 10U + digit;
        value++;
    }
    return out;
}

static int wine_startup_log_enabled(void)
{
    const char *value;

    if (wine_startup_log_state < 0) {
        value = myos_getenv("WINE_STARTUP_LOG");
        if (!value || !value[0]) value = myos_getenv("GDIDEMO_STARTUP_LOG");
        wine_startup_log_state = (value && value[0]) ?
                                 wine_startup_log_flag_enabled(value) :
                                 (MYOS_WINE_STARTUP_LOG != 0);
        if (wine_startup_log_state) {
            const char *all = myos_getenv("WINE_STARTUP_LOG_ALL");
            const char *slow = myos_getenv("WINE_STARTUP_LOG_SLOW_MS");
            wine_startup_log_all = (all && all[0]) ?
                                   wine_startup_log_flag_enabled(all) :
                                   (MYOS_WINE_STARTUP_LOG_ALL != 0);
            wine_startup_log_slow_us =
                (uint64_t)wine_startup_log_parse_uint(slow, MYOS_WINE_STARTUP_LOG_SLOW_MS) * 1000ULL;
            wine_startup_log_start_us = wine_startup_log_now_us();
            wine_startup_log_last_us = wine_startup_log_start_us;
        }
    }
    return wine_startup_log_state > 0;
}

static void wine_startup_log_event(const char *event)
{
    uint64_t now, rel, delta;
    char line[384];

    if (!MYOS_WINE_DEBUG_OUTPUT || !wine_startup_log_enabled()) return;

    now = wine_startup_log_now_us();
    rel = now - wine_startup_log_start_us;
    delta = now - wine_startup_log_last_us;
    wine_startup_log_last_us = now;

    if (!wine_startup_log_all && delta < wine_startup_log_slow_us) return;

    snprintf(line, sizeof(line),
             "[WINE-TIME:%s] t=%llu.%03llu +%llu.%03llu %s\n",
             WINE_STARTUP_LOG_COMPONENT,
             rel / 1000000ULL, (rel / 1000ULL) % 1000ULL,
             delta / 1000000ULL, (delta / 1000ULL) % 1000ULL,
             event ? event : "");
    myos_print(line);
}

#endif
