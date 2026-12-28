/* Text the components show: English by default, or an app's table (cui_set_strings).
 * Only the components that show dates link this file. */
#include "cui_internal.h"
#include <time.h>
#include <string.h>
#include <stdio.h>

static const cui_strings cui__english = {
    { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" },
    { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
    { "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday" },
    { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" },
    { "Mo", "Tu", "We", "Th", "Fr", "Sa", "Su" },
    "Today",
    false,
};

void cui_set_strings(cui_ctx *ui, const cui_strings *strings) { ui->strings = strings; }
const cui_strings *cui_get_strings(cui_ctx *ui) { return ui->strings; }

/* the app's entry when it set one, else English; i is wrapped into range */
#define CUI__STR(field, n, i) \
    int k = ((i) % (n) + (n)) % (n); \
    const char *s = ui->strings ? ui->strings->field[k] : NULL; \
    return s ? s : cui__english.field[k]

const char *cui__month_name(cui_ctx *ui, int m) { CUI__STR(month, 12, m); }
const char *cui__month_short(cui_ctx *ui, int m) { CUI__STR(month_short, 12, m); }
const char *cui__weekday_name(cui_ctx *ui, int d) { CUI__STR(weekday, 7, d); }
const char *cui__weekday_short(cui_ctx *ui, int d) { CUI__STR(weekday_short, 7, d); }
const char *cui__weekday_min(cui_ctx *ui, int d) { CUI__STR(weekday_min, 7, d); }
const char *cui__today_text(cui_ctx *ui) { return ui->strings && ui->strings->today ? ui->strings->today : cui__english.today; }
const char *cui__prev_month_text(cui_ctx *ui) { return ui->strings && ui->strings->prev_month ? ui->strings->prev_month : "Previous month"; }
const char *cui__next_month_text(cui_ctx *ui) { return ui->strings && ui->strings->next_month ? ui->strings->next_month : "Next month"; }
const char *cui__details_text(cui_ctx *ui) { return ui->strings && ui->strings->details ? ui->strings->details : "Details"; }

const char *cui__alert_text(cui_ctx *ui, int kind) {
    static const char *const name[5] = { "Note", "Tip", "Important", "Warning", "Caution" };
    const char *s = ui->strings ? ui->strings->alert[kind] : NULL;
    return s ? s : name[kind];
}

/* a diff's folded row: "1 unchanged line", "%d unchanged lines" (the app's, its first "%d" the count), in frame memory */
const char *cui__unchanged_text(cui_ctx *ui, int n) {
    if (n == 1) return ui->strings && ui->strings->unchanged_line ? ui->strings->unchanged_line : "1 unchanged line";
    const char *f = ui->strings && ui->strings->unchanged_lines ? ui->strings->unchanged_lines : "%d unchanged lines";
    const char *at = strstr(f, "%d");
    if (!at) return f;
    return cui__frame_printf(ui, "%.*s%d%s", (int)(at - f), f, n, at + 2);
}

/* "%M %Y" with the month's name and the year put in, or the app's month_year */
const char *cui__month_title(cui_ctx *ui, int m, int year) {
    const char *f = ui->strings && ui->strings->month_year ? ui->strings->month_year : "%M %Y";
    const char *name = cui__month_name(ui, m);
    char out[128];
    size_t n = 0;
    for (const char *c = f; *c && n < sizeof out - 1; c++) {
        char put[64];
        const char *add = NULL;
        if (c[0] == '%' && c[1] == 'M') { add = name; c++; }
        else if (c[0] == '%' && c[1] == 'Y') { snprintf(put, sizeof put, "%d", year); add = put; c++; }
        if (!add) { out[n++] = *c; continue; }
        size_t k = strlen(add);
        if (k > sizeof out - 1 - n) break;   /* (a whole name or nothing: never half a character) */
        memcpy(out + n, add, k);
        n += k;
    }
    out[n] = 0;
    return cui__frame_strdup(ui, out, (int)n);
}

bool cui__day_first(cui_ctx *ui) { return ui->strings && ui->strings->day_first; }
const char *cui__date_md(cui_ctx *ui, int month0, int day) {
    const char *mo = cui__month_short(ui, month0);
    return cui__day_first(ui) ? cui__frame_printf(ui, "%d %s", day, mo) : cui__frame_printf(ui, "%s %d", mo, day);
}
const char *cui__date_mdy(cui_ctx *ui, int month0, int day, int year) {
    const char *mo = cui__month_short(ui, month0);
    return cui__day_first(ui) ? cui__frame_printf(ui, "%d %s %d", day, mo, year) : cui__frame_printf(ui, "%s %d, %d", mo, day, year);
}

/* a byte count: "512 bytes", "4.2 KB", "18 MB" (powers of 1000) */
const char *cui__size_text(cui_ctx *ui, double v) {
    if (v < 1000) return cui__frame_printf(ui, "%.0f bytes", v);
    static const char *u[] = { "KB", "MB", "GB", "TB" };
    int k = 0;
    v /= 1000;   /* at least 1 KB here */
    while (v >= 1000 && k < 3) { v /= 1000; k++; }
    return cui__frame_printf(ui, v < 10 ? "%.1f %s" : "%.0f %s", v, u[k]);
}

const char *cui__mmss(cui_ctx *ui, float s) {
    if (!(s >= 0)) s = 0;
    int t = (int)s;
    return cui__frame_printf(ui, "%d:%02d", t / 60, t % 60);
}

/* minutes east of UTC of the local time zone at time t */
int cui__utc_offset(int64_t t64) {
    time_t t = (time_t)t64;
    struct tm lt, gt;
    /* a time out of range for struct tm fails and leaves both unset: treat it as UTC */
#if defined(_WIN32)
    if (localtime_s(&lt, &t) != 0 || gmtime_s(&gt, &t) != 0) return 0;
#else
    if (!localtime_r(&t, &lt) || !gmtime_r(&t, &gt)) return 0;
#endif
    int d = (lt.tm_year - gt.tm_year) * 366 + (lt.tm_yday - gt.tm_yday);
    if (d > 1) d = -1;
    if (d < -1) d = 1;
    return d * 1440 + (lt.tm_hour - gt.tm_hour) * 60 + (lt.tm_min - gt.tm_min);
}
