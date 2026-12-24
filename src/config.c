#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define OFF(f) offsetof(struct vh_config, f)
#define SZ(f) sizeof(((struct vh_config *)0)->f)

const char *const vh_method_names[] = {"byte", "block", "rdwr", "auto", NULL};
static const char *const imb_names[] = {"off", "warn", "poweroff", NULL};

static const struct vh_setting settings[] = {
    {"sensor", VH_T_STR, OFF(sensor), SZ(sensor), 0, 0, NULL, NULL,
     "Data source: \"i2c\" reads the card; \"sim:/path/file\" reads six amp values from a file (testing)."},
    {"bus", VH_T_AUTOINT, OFF(bus), 0, -1, 255, NULL, NULL,
     "I2C bus number (the N in /dev/i2c-N), or \"auto\" to probe the NVIDIA adapters."},
    {"addr", VH_T_HEX, OFF(addr), 0, 0x03, 0x77, NULL, NULL,
     "I2C address of the monitoring chip."},
    {"method", VH_T_ENUM, OFF(method), 0, 0, 0, vh_method_names, NULL,
     "How to read: \"byte\" (24 SMBus byte reads; works everywhere, most CPU), \"block\" (one SMBus block read; least CPU), \"rdwr\" (one raw I2C transfer), or \"auto\" (block if it matches byte, else byte)."},
    {"interval", VH_T_MILLI, OFF(interval_ms), 0, 50, 60000, NULL, "s",
     "Time between readings while any pin needs watching."},
    {"slow_interval", VH_T_MILLI, OFF(slow_interval_ms), 0, 0, 600000, NULL, "s",
     "Time between readings while every pin is below \"slow_below\" and nothing is wrong. Each reading costs about 4 ms of CPU inside the NVIDIA driver, so this is what keeps the guard cheap. 0 disables."},
    {"slow_below", VH_T_MILLI, OFF(slow_below_ma), 0, 100, 40000, NULL, "A",
     "Hottest-pin current below which the slow interval is used."},

    {"warn", VH_T_MILLI, OFF(warn_ma), 0, 100, 40000, NULL, "A",
     "Log a warning when any pin is at or above this current."},
    {"trip", VH_T_MILLI, OFF(trip_ma), 0, 100, 40000, NULL, "A",
     "Power off when any pin stays at or above this current."},
    {"trip_samples", VH_T_INT, OFF(trip_samples), 0, 1, 1000, NULL, NULL,
     "Consecutive readings at or above \"trip\" before powering off."},

    {"imbalance_action", VH_T_ENUM, OFF(imbalance_action), 0, 0, 0, imb_names, NULL,
     "What to do on sustained imbalance between pins: \"off\", \"warn\" or \"poweroff\"."},
    {"imbalance_spread", VH_T_INT, OFF(imbalance_pct), 0, 5, 1000, NULL, "%",
     "Imbalance means (highest pin - lowest pin) is at least this percentage of the average pin current."},
    {"imbalance_min_total", VH_T_MILLI, OFF(imbalance_min_total_ma), 0, 1000, 100000, NULL, "A",
     "Only check imbalance when the total connector current is at least this (idle readings are noise)."},
    {"imbalance_samples", VH_T_INT, OFF(imbalance_samples), 0, 1, 10000, NULL, NULL,
     "Consecutive imbalanced readings before acting."},

    {"log_interval", VH_T_INT, OFF(log_interval_s), 0, 1, 3600, NULL, "s",
     "Minimum time between repeated warning lines."},
    {"summary_interval", VH_T_INT, OFF(summary_interval_s), 0, 0, 86400, NULL, "s",
     "Log one line this often with the number of readings and the peak values seen, as a record that the guard was working. 0 disables."},
    {"trip_command", VH_T_STR, OFF(trip_command), SZ(trip_command), 0, 0, NULL, NULL,
     "Shell command run on a trip. If it fails, built-in poweroff commands are tried."},
    {"trip_log_dir", VH_T_STR, OFF(trip_log_dir), SZ(trip_log_dir), 0, 0, NULL, NULL,
     "Directory for the trip report written just before powering off."},
    {"force_off_after", VH_T_INT, OFF(force_off_after_s), 0, 0, 3600, NULL, "s",
     "If the fault is still present this long after a trip, cut power immediately without a clean shutdown. 0 disables."},
    {"dry_run", VH_T_BOOL, OFF(dry_run), 0, 0, 1, NULL, NULL,
     "Log what would happen on a trip instead of powering off."},
};

const struct vh_setting *vh_settings(size_t *count)
{
    if (count)
        *count = sizeof(settings) / sizeof(settings[0]);
    return settings;
}

void vh_config_defaults(struct vh_config *c)
{
    memset(c, 0, sizeof(*c));
    strcpy(c->sensor, "i2c");
    c->bus = -1;
    c->addr = 0x2b;
    c->method = VH_METHOD_AUTO;
    c->interval_ms = 500;
    c->slow_interval_ms = 5000;
    c->slow_below_ma = 6000;
    c->warn_ma = 8800;
    c->trip_ma = 9200;
    c->trip_samples = 3;
    c->imbalance_action = VH_IMB_WARN;
    c->imbalance_pct = 50;
    c->imbalance_min_total_ma = 15000;
    c->imbalance_samples = 10;
    c->log_interval_s = 5;
    c->summary_interval_s = 3600;
    strcpy(c->trip_command, "systemctl poweroff");
    strcpy(c->trip_log_dir, "/var/log");
    c->force_off_after_s = 30;
    c->dry_run = 0;
}

static int *int_field(struct vh_config *c, const struct vh_setting *s)
{
    return (int *)((char *)c + s->off);
}

static int fail(char *err, size_t errlen, const char *key, const char *msg)
{
    snprintf(err, errlen, "%s: %s", key, msg);
    return -1;
}

static int check_range(const struct vh_setting *s, long v, double scale, char *err, size_t errlen)
{
    if (v >= s->min && v <= s->max)
        return 0;
    snprintf(err, errlen, "%s: must be between %g and %g%s%s", s->key, s->min / scale,
             s->max / scale, s->unit ? " " : "", s->unit ? s->unit : "");
    return -1;
}

int vh_config_set(struct vh_config *c, const char *key, const char *val, char *err, size_t errlen)
{
    const struct vh_setting *s = NULL;
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); i++)
        if (strcmp(settings[i].key, key) == 0)
            s = &settings[i];
    if (!s)
        return fail(err, errlen, key, "unknown setting");

    char *end;
    long v;
    switch (s->type) {
    case VH_T_STR:
        if (strlen(val) >= s->size)
            return fail(err, errlen, key, "value too long");
        strcpy((char *)c + s->off, val);
        return 0;

    case VH_T_AUTOINT:
        if (strcasecmp(val, "auto") == 0) {
            *int_field(c, s) = -1;
            return 0;
        }
        /* fall through */
    case VH_T_INT:
    case VH_T_HEX:
        errno = 0;
        v = strtol(val, &end, 0);
        if (errno || end == val || *end)
            return fail(err, errlen, key, "not a whole number");
        if (s->type == VH_T_AUTOINT && v < 0)
            return fail(err, errlen, key, "must be a bus number or \"auto\"");
        if (check_range(s, v, 1.0, err, errlen))
            return -1;
        *int_field(c, s) = (int)v;
        return 0;

    case VH_T_MILLI: {
        errno = 0;
        double d = strtod(val, &end);
        if (errno || end == val || *end || !(d >= 0 && d < 1e6))
            return fail(err, errlen, key, "not a number");
        v = (long)(d * 1000.0 + 0.5);
        if (check_range(s, v, 1000.0, err, errlen))
            return -1;
        *int_field(c, s) = (int)v;
        return 0;
    }

    case VH_T_BOOL:
        if (!strcasecmp(val, "true") || !strcasecmp(val, "yes") || !strcasecmp(val, "on") ||
            !strcmp(val, "1"))
            *int_field(c, s) = 1;
        else if (!strcasecmp(val, "false") || !strcasecmp(val, "no") || !strcasecmp(val, "off") ||
                 !strcmp(val, "0"))
            *int_field(c, s) = 0;
        else
            return fail(err, errlen, key, "must be true or false");
        return 0;

    case VH_T_ENUM:
        for (int i = 0; s->choices[i]; i++)
            if (strcasecmp(val, s->choices[i]) == 0) {
                *int_field(c, s) = i;
                return 0;
            }
        return fail(err, errlen, key, "not one of the allowed values");
    }
    return fail(err, errlen, key, "internal error");
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = '\0';
    return s;
}

int vh_config_load(struct vh_config *c, const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(err, errlen, "%s: %s", path, strerror(errno));
        return -1;
    }
    char line[1024], sub[256];
    int lineno = 0, rc = 0;
    while (fgets(line, sizeof(line), f)) {
        lineno++;
        char *p = trim(line);
        if (!*p || *p == '#')
            continue;
        char *eq = strchr(p, '=');
        if (!eq) {
            snprintf(err, errlen, "%s:%d: expected key = value", path, lineno);
            rc = -1;
            break;
        }
        *eq = '\0';
        if (vh_config_set(c, trim(p), trim(eq + 1), sub, sizeof(sub))) {
            snprintf(err, errlen, "%s:%d: %s", path, lineno, sub);
            rc = -1;
            break;
        }
    }
    fclose(f);
    return rc;
}

int vh_config_validate(const struct vh_config *c, char *err, size_t errlen)
{
    if (c->warn_ma > c->trip_ma) {
        snprintf(err, errlen, "warn (%g A) must not be above trip (%g A)", c->warn_ma / 1000.0,
                 c->trip_ma / 1000.0);
        return -1;
    }
    if (strcmp(c->sensor, "i2c") != 0 && strncmp(c->sensor, "sim:", 4) != 0) {
        snprintf(err, errlen, "sensor: must be \"i2c\" or \"sim:/path/file\"");
        return -1;
    }
    return 0;
}

void vh_config_print(const struct vh_config *c, FILE *out)
{
    struct vh_config *m = (struct vh_config *)c; /* int_field() only reads here */
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); i++) {
        const struct vh_setting *s = &settings[i];
        fprintf(out, "# %s", s->help);
        if (s->unit)
            fprintf(out, " Unit: %s.", s->unit);
        fprintf(out, "\n%s = ", s->key);
        switch (s->type) {
        case VH_T_STR:
            fprintf(out, "%s", (const char *)c + s->off);
            break;
        case VH_T_AUTOINT:
            if (*int_field(m, s) < 0) {
                fprintf(out, "auto");
                break;
            }
            /* fall through */
        case VH_T_INT:
            fprintf(out, "%d", *int_field(m, s));
            break;
        case VH_T_HEX:
            fprintf(out, "0x%02x", *int_field(m, s));
            break;
        case VH_T_MILLI:
            fprintf(out, "%g", *int_field(m, s) / 1000.0);
            break;
        case VH_T_BOOL:
            fprintf(out, "%s", *int_field(m, s) ? "true" : "false");
            break;
        case VH_T_ENUM:
            fprintf(out, "%s", s->choices[*int_field(m, s)]);
            break;
        }
        fprintf(out, "\n\n");
    }
}
