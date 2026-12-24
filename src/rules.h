/* Rule evaluation. No I/O and no clock: sample in, verdict out, so the same
 * code can be unit-tested and reused by a display front end. */
#ifndef VH_RULES_H
#define VH_RULES_H

#include "config.h"
#include "sample.h"

enum vh_level { VH_OK, VH_WARN, VH_TRIP };

/* Derived figures for one sample. */
struct vh_stats {
    int valid_pins;
    int32_t total_ma;
    int32_t total_mw;
    int32_t avg_ma;
    int32_t max_ma, min_ma;
    int max_pin, min_pin; /* 0-based; -1 if no valid pin */
    int spread_pct;       /* (max - min) * 100 / avg; -1 unless all pins valid and avg > 0 */
};

struct vh_verdict {
    enum vh_level level;
    unsigned warn_pins; /* bitmask: pin at or above "warn" in this sample */
    unsigned over_pins; /* bitmask: pin at or above "trip" in this sample */
    unsigned trip_pins; /* bitmask: pin over "trip" for trip_samples in a row */
    bool imbalanced;    /* this sample is imbalanced */
    bool imbalance_fired; /* imbalance sustained for imbalance_samples */
    struct vh_stats stats;
};

/* Carried between samples. Zero-initialise. */
struct vh_rules_state {
    unsigned over_count[VH_PINS];
    unsigned imb_count;
};

void vh_sample_stats(const struct vh_sample *s, struct vh_stats *out);
void vh_rules_eval(const struct vh_config *cfg, struct vh_rules_state *st,
                   const struct vh_sample *s, struct vh_verdict *out);

/* True when nothing needs close watching, so the next reading can wait for
 * slow_interval: all six pins read cleanly, the hottest is below slow_below,
 * and there is no warning, over-limit pin or imbalance. */
bool vh_rules_quiet(const struct vh_config *cfg, const struct vh_verdict *v);

/* One-line text forms, shared by logs, the trip report and the CLI. */
void vh_format_sample(char *buf, size_t n, const struct vh_sample *s, const struct vh_stats *st);
void vh_format_reason(char *buf, size_t n, const struct vh_config *cfg, const struct vh_sample *s,
                      const struct vh_verdict *v);

#endif
