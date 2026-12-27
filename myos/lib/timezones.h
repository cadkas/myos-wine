/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* timezones.h - the time zones MyOS knows: for the kernel (kernel/timecfg.c), for Windows programs (ntdll, the registry) and for everybody who shows a list.
 *
 * A zone = its name in TIME.CFG (IANA), its time without summer time, the rule of its summer time, the name Windows gives it (the key below "Time Zones", which
 * .NET, Java and installers look up; which one belongs to which IANA name: CLDR's windowsZones) and the places people look for.  Sorted from west to east.
 * The rules are those of 2026; `python build/tzcheck.py` compares names, times and rules with the registry of the Windows it runs on.
 * What people read ("where") stands in the translation list (userland/gui/lang_de.h). */
#ifndef MYOS_TIMEZONES_H
#define MYOS_TIMEZONES_H

/* The time server as long as nobody chose another one (TIME.CFG, "server=").  Its operator allows it for products (developers.google.com/time/faq); the spare
 * is asked when it does not answer.  pool.ntp.org, the choice until 2026-12-27, must not be built into a system whose maker has no name of its own there
 * (www.ntppool.org/en/vendors.html): that name in TIME.CFG means "the usual one" - it stands in every file MyOS has written until then. */
#define TZ_TIME_SERVER "time.google.com"
#define TZ_TIME_SPARE  "time.cloudflare.com"

/* when the clock is changed: the week-th weekday (0 = Sunday, week 5 = the last one) of a month at an hour of the time that ends then; hour 24 = the end of that day */
typedef struct { unsigned char month, week, wday, hour; } tz_change_t;
typedef struct { tz_change_t on, off; } tz_rule_t;                               /* to summer time, back from it */
enum { TZR_NONE, TZR_EU, TZR_US, TZR_AU, TZR_NZ, TZR_CHILE, TZR_ISRAEL, TZR_EGYPT };

typedef struct { const char *name; short std; unsigned char rule; const char *win, *dlt, *where; } tz_zone_t;
static const tz_zone_t tz_zones[] = {
    { "Pacific/Honolulu",    -600, TZR_NONE,  "Hawaiian Standard Time",           "Hawaiian Daylight Time",           "Hawaii" },
    { "America/Anchorage",   -540, TZR_US,    "Alaskan Standard Time",            "Alaskan Daylight Time",            "Alaska" },
    { "America/Los_Angeles", -480, TZR_US,    "Pacific Standard Time",            "Pacific Daylight Time",            "Los Angeles, San Francisco, Seattle, Vancouver" },
    { "America/Denver",      -420, TZR_US,    "Mountain Standard Time",           "Mountain Daylight Time",           "Denver, Salt Lake City, Calgary" },
    { "America/Phoenix",     -420, TZR_NONE,  "US Mountain Standard Time",        "US Mountain Daylight Time",        "Arizona" },
    { "America/Chicago",     -360, TZR_US,    "Central Standard Time",            "Central Daylight Time",            "Chicago, Dallas, Houston, Winnipeg" },
    { "America/Mexico_City", -360, TZR_NONE,  "Central Standard Time (Mexico)",   "Central Daylight Time (Mexico)",   "Mexico City, Guadalajara, Monterrey" },
    { "America/Guatemala",   -360, TZR_NONE,  "Central America Standard Time",    "Central America Daylight Time",    "Guatemala, San Salvador, San Jose" },
    { "America/Regina",      -360, TZR_NONE,  "Canada Central Standard Time",     "Canada Central Daylight Time",     "Saskatchewan" },
    { "America/New_York",    -300, TZR_US,    "Eastern Standard Time",            "Eastern Daylight Time",            "New York, Washington, Miami, Toronto" },
    { "America/Bogota",      -300, TZR_NONE,  "SA Pacific Standard Time",         "SA Pacific Daylight Time",         "Bogota, Lima, Quito" },
    { "America/Halifax",     -240, TZR_US,    "Atlantic Standard Time",           "Atlantic Daylight Time",           "Halifax" },
    { "America/Caracas",     -240, TZR_NONE,  "Venezuela Standard Time",          "Venezuela Daylight Time",          "Caracas" },
    { "America/La_Paz",      -240, TZR_NONE,  "SA Western Standard Time",         "SA Western Daylight Time",         "La Paz, Manaus, San Juan" },
    { "America/Santiago",    -240, TZR_CHILE, "Pacific SA Standard Time",         "Pacific SA Daylight Time",         "Santiago" },
    { "America/St_Johns",    -210, TZR_US,    "Newfoundland Standard Time",       "Newfoundland Daylight Time",       "Newfoundland" },
    { "America/Argentina/Buenos_Aires", -180, TZR_NONE, "Argentina Standard Time", "Argentina Daylight Time",         "Buenos Aires" },
    { "America/Sao_Paulo",   -180, TZR_NONE,  "E. South America Standard Time",   "E. South America Daylight Time",   "Brasilia, Sao Paulo, Rio de Janeiro" },
    { "America/Montevideo",  -180, TZR_NONE,  "Montevideo Standard Time",         "Montevideo Daylight Time",         "Montevideo" },
    { "Atlantic/Azores",     -60,  TZR_EU,    "Azores Standard Time",             "Azores Daylight Time",             "Azores" },
    { "UTC",                 0,    TZR_NONE,  "UTC",                              "Coordinated Universal Time",       "Coordinated Universal Time" },
    { "Atlantic/Reykjavik",  0,    TZR_NONE,  "Greenwich Standard Time",          "Greenwich Daylight Time",          "Reykjavik, Accra, Dakar" },
    { "Europe/London",       0,    TZR_EU,    "GMT Standard Time",                "GMT Daylight Time",                "London, Dublin, Lisbon" },
    { "Africa/Lagos",        60,   TZR_NONE,  "W. Central Africa Standard Time",  "W. Central Africa Daylight Time",  "Lagos, Algiers, Tunis" },
    { "Europe/Berlin",       60,   TZR_EU,    "W. Europe Standard Time",          "W. Europe Daylight Time",          "Berlin, Vienna, Zurich, Rome, Stockholm, Amsterdam" },
    { "Europe/Paris",        60,   TZR_EU,    "Romance Standard Time",            "Romance Daylight Time",            "Paris, Madrid, Brussels, Copenhagen" },
    { "Europe/Budapest",     60,   TZR_EU,    "Central Europe Standard Time",     "Central Europe Daylight Time",     "Prague, Budapest, Belgrade, Bratislava, Ljubljana" },
    { "Europe/Warsaw",       60,   TZR_EU,    "Central European Standard Time",   "Central European Daylight Time",   "Warsaw, Zagreb, Sarajevo, Skopje" },
    { "Africa/Cairo",        120,  TZR_EGYPT, "Egypt Standard Time",              "Egypt Daylight Time",              "Cairo" },
    { "Africa/Johannesburg", 120,  TZR_NONE,  "South Africa Standard Time",       "South Africa Daylight Time",       "Johannesburg, Cape Town, Harare" },
    { "Asia/Jerusalem",      120,  TZR_ISRAEL, "Israel Standard Time",            "Israel Daylight Time",             "Jerusalem, Tel Aviv" },
    { "Europe/Bucharest",    120,  TZR_EU,    "GTB Standard Time",                "GTB Daylight Time",                "Athens, Bucharest" },
    { "Europe/Helsinki",     120,  TZR_EU,    "FLE Standard Time",                "FLE Daylight Time",                "Helsinki, Kyiv, Riga, Sofia, Tallinn, Vilnius" },
    { "Africa/Nairobi",      180,  TZR_NONE,  "E. Africa Standard Time",          "E. Africa Daylight Time",          "Nairobi, Addis Ababa" },
    { "Asia/Baghdad",        180,  TZR_NONE,  "Arabic Standard Time",             "Arabic Daylight Time",             "Baghdad" },
    { "Asia/Riyadh",         180,  TZR_NONE,  "Arab Standard Time",               "Arab Daylight Time",               "Riyadh, Kuwait, Doha" },
    { "Europe/Istanbul",     180,  TZR_NONE,  "Turkey Standard Time",             "Turkey Daylight Time",             "Istanbul, Ankara" },
    { "Europe/Moscow",       180,  TZR_NONE,  "Russian Standard Time",            "Russian Daylight Time",            "Moscow, St. Petersburg" },
    { "Asia/Tehran",         210,  TZR_NONE,  "Iran Standard Time",               "Iran Daylight Time",               "Tehran" },
    { "Asia/Baku",           240,  TZR_NONE,  "Azerbaijan Standard Time",         "Azerbaijan Daylight Time",         "Baku, Tbilisi, Yerevan" },
    { "Asia/Dubai",          240,  TZR_NONE,  "Arabian Standard Time",            "Arabian Daylight Time",            "Dubai, Abu Dhabi, Muscat" },
    { "Asia/Kabul",          270,  TZR_NONE,  "Afghanistan Standard Time",        "Afghanistan Daylight Time",        "Kabul" },
    { "Asia/Karachi",        300,  TZR_NONE,  "Pakistan Standard Time",           "Pakistan Daylight Time",           "Karachi, Lahore, Islamabad" },
    { "Asia/Tashkent",       300,  TZR_NONE,  "West Asia Standard Time",          "West Asia Daylight Time",          "Tashkent, Almaty, Astana" },
    { "Asia/Yekaterinburg",  300,  TZR_NONE,  "Ekaterinburg Standard Time",       "Ekaterinburg Daylight Time",       "Yekaterinburg" },
    { "Asia/Colombo",        330,  TZR_NONE,  "Sri Lanka Standard Time",          "Sri Lanka Daylight Time",          "Colombo" },
    { "Asia/Kolkata",        330,  TZR_NONE,  "India Standard Time",              "India Daylight Time",              "Delhi, Mumbai, Kolkata, Chennai" },
    { "Asia/Kathmandu",      345,  TZR_NONE,  "Nepal Standard Time",              "Nepal Daylight Time",              "Kathmandu" },
    { "Asia/Dhaka",          360,  TZR_NONE,  "Bangladesh Standard Time",         "Bangladesh Daylight Time",         "Dhaka" },
    { "Asia/Omsk",           360,  TZR_NONE,  "Omsk Standard Time",               "Omsk Daylight Time",               "Omsk" },
    { "Asia/Yangon",         390,  TZR_NONE,  "Myanmar Standard Time",            "Myanmar Daylight Time",            "Yangon" },
    { "Asia/Bangkok",        420,  TZR_NONE,  "SE Asia Standard Time",            "SE Asia Daylight Time",            "Bangkok, Hanoi, Jakarta" },
    { "Asia/Novosibirsk",    420,  TZR_NONE,  "N. Central Asia Standard Time",    "N. Central Asia Daylight Time",    "Novosibirsk, Krasnoyarsk" },
    { "Asia/Irkutsk",        480,  TZR_NONE,  "North Asia East Standard Time",    "North Asia East Daylight Time",    "Irkutsk" },
    { "Asia/Shanghai",       480,  TZR_NONE,  "China Standard Time",              "China Daylight Time",              "Beijing, Shanghai, Hong Kong" },
    { "Asia/Singapore",      480,  TZR_NONE,  "Singapore Standard Time",          "Singapore Daylight Time",          "Singapore, Kuala Lumpur, Manila" },
    { "Asia/Taipei",         480,  TZR_NONE,  "Taipei Standard Time",             "Taipei Daylight Time",             "Taipei" },
    { "Australia/Perth",     480,  TZR_NONE,  "W. Australia Standard Time",       "W. Australia Daylight Time",       "Perth" },
    { "Asia/Seoul",          540,  TZR_NONE,  "Korea Standard Time",              "Korea Daylight Time",              "Seoul" },
    { "Asia/Tokyo",          540,  TZR_NONE,  "Tokyo Standard Time",              "Tokyo Daylight Time",              "Tokyo, Osaka, Sapporo" },
    { "Asia/Yakutsk",        540,  TZR_NONE,  "Yakutsk Standard Time",            "Yakutsk Daylight Time",            "Yakutsk" },
    { "Australia/Adelaide",  570,  TZR_AU,    "Cen. Australia Standard Time",     "Cen. Australia Daylight Time",     "Adelaide" },
    { "Australia/Darwin",    570,  TZR_NONE,  "AUS Central Standard Time",        "AUS Central Daylight Time",        "Darwin" },
    { "Asia/Vladivostok",    600,  TZR_NONE,  "Vladivostok Standard Time",        "Vladivostok Daylight Time",        "Vladivostok" },
    { "Australia/Brisbane",  600,  TZR_NONE,  "E. Australia Standard Time",       "E. Australia Daylight Time",       "Brisbane" },
    { "Australia/Hobart",    600,  TZR_AU,    "Tasmania Standard Time",           "Tasmania Daylight Time",           "Hobart" },
    { "Australia/Sydney",    600,  TZR_AU,    "AUS Eastern Standard Time",        "AUS Eastern Daylight Time",        "Sydney, Melbourne, Canberra" },
    { "Pacific/Guadalcanal", 660,  TZR_NONE,  "Central Pacific Standard Time",    "Central Pacific Daylight Time",    "Solomon Islands, New Caledonia" },
    { "Pacific/Auckland",    720,  TZR_NZ,    "New Zealand Standard Time",        "New Zealand Daylight Time",        "Auckland, Wellington" },
    { "Pacific/Fiji",        720,  TZR_NONE,  "Fiji Standard Time",               "Fiji Daylight Time",               "Fiji" },
};
#define TZ_COUNT ((int)(sizeof(tz_zones) / sizeof(tz_zones[0])))

/* the changes of zone z in its own time, as Windows keeps them ("TZI"); returns 0 for a zone without summer time */
static inline int tz_changes(const tz_zone_t *z, tz_rule_t *r) {
    static const tz_rule_t rules[] = {
        { { 0, 0, 0, 0 },  { 0, 0, 0, 0 } },
        { { 3, 5, 0, 1 },  { 10, 5, 0, 1 } },                                    /* Europe: at 1:00 UTC everywhere (made to local time below) */
        { { 3, 2, 0, 2 },  { 11, 1, 0, 2 } },
        { { 10, 1, 0, 2 }, { 4, 1, 0, 3 } },
        { { 9, 5, 0, 2 },  { 4, 1, 0, 3 } },
        { { 9, 1, 6, 24 }, { 4, 1, 6, 24 } },                                    /* Chile: the first Saturday, midnight */
        { { 3, 4, 5, 2 },  { 10, 5, 0, 2 } },                                    /* Israel: Friday before the last Sunday of March (nearly always the fourth one) */
        { { 4, 5, 5, 0 },  { 10, 5, 4, 24 } },                                   /* Egypt: the last Friday of April, the last Thursday of October */
    };
    *r = rules[z->rule];
    if (z->rule == TZR_EU) { r->on.hour = (unsigned char)(1 + z->std / 60); r->off.hour = (unsigned char)(2 + z->std / 60); }
    return z->rule != TZR_NONE;
}

/* ---- the calendar (days since 1970; after Howard Hinnant's algorithm) ---- */
static inline long long tz_days(int y, int m, int d) {
    long long era; int yoe, doy;
    y -= m <= 2; era = (y >= 0 ? y : y - 399) / 400; yoe = y - (int)era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static inline int tz_year(long long days) {
    int y = (int)(1970 + (days * 400) / 146097);
    while (tz_days(y, 1, 1) > days) y--;
    while (tz_days(y + 1, 1, 1) <= days) y++;
    return y;
}
static inline long long tz_when(int year, const tz_change_t *c) {                /* seconds since 1970, as if that local time were UTC */
    long long first = tz_days(year, c->month, 1), next = tz_days(year + (c->month == 12), c->month == 12 ? 1 : c->month + 1, 1), day;
    const int w = (int)((first + 4) % 7);                                        /* the weekday of the first (1.1.1970 was a Thursday) */
    day = first + (c->wday - w + 7) % 7 + 7 * (c->week - 1);
    while (day >= next) day -= 7;
    return day * 86400 + c->hour * 3600ll;
}
/* minutes east of UTC at this moment (seconds since 1970, UTC); *dst = summer time */
static inline int tz_offset(const tz_zone_t *z, long long utc, int *dst) {
    tz_rule_t r;
    int d = 0;
    if (tz_changes(z, &r)) {
        const long long local = utc + z->std * 60ll;
        const int y = tz_year((local - ((local % 86400) + 86400) % 86400) / 86400);
        static const tz_change_t sunday = { 3, 5, 0, 2 };
        const long long on = z->rule == TZR_ISRAEL ? tz_when(y, &sunday) - 2 * 86400 : tz_when(y, &r.on), off = tz_when(y, &r.off) - 3600;       /* both in the zone's time without summer time */
        d = on < off ? local >= on && local < off : local >= on || local < off;
    }
    if (dst) *dst = d;
    return z->std + (d ? 60 : 0);
}
static inline int tz_find(const char *name) {
    for (int i = 0; i < TZ_COUNT; i++) {
        const char *a = tz_zones[i].name, *b = name;
        while (*a && *a == *b) { a++; b++; }
        if (*a == *b) return i;
    }
    return -1;
}
#endif
