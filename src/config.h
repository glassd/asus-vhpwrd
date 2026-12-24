/* Settings: one struct, described by one table.
 *
 * Every setting is declared once in config.c. The config file parser, the
 * `-o key=value` command-line override and `--print-config` are all driven by
 * that table, and vh_settings() exposes it so a future settings UI can list
 * keys, types, ranges and help text without duplicating them. */
#ifndef VH_CONFIG_H
#define VH_CONFIG_H

#include <stddef.h>
#include <stdio.h>

#define VH_DEFAULT_CONFIG "/etc/asus-vhpwrd.conf"

/* VH_METHOD_COUNT counts the real methods; "auto" is resolved to one of them
 * when the sensor is opened. */
enum vh_method { VH_METHOD_BYTE, VH_METHOD_BLOCK, VH_METHOD_RDWR, VH_METHOD_COUNT, VH_METHOD_AUTO = VH_METHOD_COUNT };
enum vh_imb_action { VH_IMB_OFF, VH_IMB_WARN, VH_IMB_POWEROFF };

struct vh_config {
    char sensor[256]; /* "i2c" or "sim:/path" */
    int bus;          /* -1 = auto-detect */
    int addr;
    int method; /* enum vh_method */
    int interval_ms;
    int slow_interval_ms; /* 0 = always use interval_ms */
    int slow_below_ma;

    int warn_ma;
    int trip_ma;
    int trip_samples;

    int imbalance_action; /* enum vh_imb_action */
    int imbalance_pct;
    int imbalance_min_total_ma;
    int imbalance_samples;

    int log_interval_s;
    int summary_interval_s; /* 0 = no periodic summary */
    char trip_command[256];
    char trip_log_dir[256];
    int force_off_after_s;
    int dry_run;
};

enum vh_type {
    VH_T_STR,
    VH_T_INT,
    VH_T_AUTOINT, /* integer, or "auto" (stored as -1) */
    VH_T_HEX,     /* integer, printed as hex */
    VH_T_MILLI,   /* decimal in the file (amps, seconds), stored x1000 */
    VH_T_BOOL,
    VH_T_ENUM,
};

struct vh_setting {
    const char *key;
    enum vh_type type;
    size_t off;  /* offset into struct vh_config */
    size_t size; /* buffer size, VH_T_STR only */
    long min, max; /* in stored units */
    const char *const *choices; /* VH_T_ENUM only, NULL-terminated */
    const char *unit;
    const char *help;
};

const struct vh_setting *vh_settings(size_t *count);
extern const char *const vh_method_names[];

void vh_config_defaults(struct vh_config *c);
/* All return 0 on success, -1 with a message in err on failure. */
int vh_config_set(struct vh_config *c, const char *key, const char *val, char *err, size_t errlen);
int vh_config_load(struct vh_config *c, const char *path, char *err, size_t errlen);
int vh_config_validate(const struct vh_config *c, char *err, size_t errlen);
void vh_config_print(const struct vh_config *c, FILE *out);

#endif
