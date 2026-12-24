#include "rules.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void vh_sample_stats(const struct vh_sample *s, struct vh_stats *out)
{
    memset(out, 0, sizeof(*out));
    out->max_pin = out->min_pin = -1;
    out->spread_pct = -1;
    int64_t mw = 0;
    for (int i = 0; i < VH_PINS; i++) {
        const struct vh_pin *p = &s->pin[i];
        if (!p->valid)
            continue;
        out->valid_pins++;
        out->total_ma += p->ma;
        mw += (int64_t)p->mv * p->ma / 1000;
        if (out->max_pin < 0 || p->ma > out->max_ma) {
            out->max_ma = p->ma;
            out->max_pin = i;
        }
        if (out->min_pin < 0 || p->ma < out->min_ma) {
            out->min_ma = p->ma;
            out->min_pin = i;
        }
    }
    out->total_mw = (int32_t)mw;
    if (out->valid_pins > 0)
        out->avg_ma = out->total_ma / out->valid_pins;
    if (out->valid_pins == VH_PINS && out->avg_ma > 0)
        out->spread_pct = (int)((int64_t)(out->max_ma - out->min_ma) * 100 / out->avg_ma);
}

void vh_rules_eval(const struct vh_config *cfg, struct vh_rules_state *st,
                   const struct vh_sample *s, struct vh_verdict *out)
{
    memset(out, 0, sizeof(*out));
    vh_sample_stats(s, &out->stats);

    /* Per-pin overcurrent. An invalid reading neither counts nor resets:
     * one bad read must not hide a real fault, and must not cause a trip. */
    for (int i = 0; i < VH_PINS; i++) {
        const struct vh_pin *p = &s->pin[i];
        if (!p->valid)
            continue;
        if (p->ma >= cfg->warn_ma)
            out->warn_pins |= 1u << i;
        if (p->ma >= cfg->trip_ma) {
            out->over_pins |= 1u << i;
            if (st->over_count[i] < (unsigned)cfg->trip_samples)
                st->over_count[i]++;
            if (st->over_count[i] >= (unsigned)cfg->trip_samples)
                out->trip_pins |= 1u << i;
        } else {
            st->over_count[i] = 0;
        }
    }

    /* Imbalance: only meaningful with all six pins and real load. */
    if (cfg->imbalance_action != VH_IMB_OFF && out->stats.valid_pins == VH_PINS) {
        if (out->stats.total_ma >= cfg->imbalance_min_total_ma &&
            out->stats.spread_pct >= cfg->imbalance_pct) {
            out->imbalanced = true;
            if (st->imb_count < (unsigned)cfg->imbalance_samples)
                st->imb_count++;
            if (st->imb_count >= (unsigned)cfg->imbalance_samples)
                out->imbalance_fired = true;
        } else {
            st->imb_count = 0;
        }
    }

    if (out->trip_pins || (out->imbalance_fired && cfg->imbalance_action == VH_IMB_POWEROFF))
        out->level = VH_TRIP;
    else if (out->warn_pins || out->imbalance_fired)
        out->level = VH_WARN;
}

bool vh_rules_quiet(const struct vh_config *cfg, const struct vh_verdict *v)
{
    return cfg->slow_interval_ms > cfg->interval_ms && v->level == VH_OK && !v->over_pins &&
           !v->imbalanced && v->stats.valid_pins == VH_PINS && v->stats.max_ma < cfg->slow_below_ma;
}

static void appendf(char *buf, size_t n, size_t *off, const char *fmt, ...)
{
    if (*off >= n)
        return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(buf + *off, n - *off, fmt, ap);
    va_end(ap);
    if (w > 0)
        *off += (size_t)w;
}

void vh_format_sample(char *buf, size_t n, const struct vh_sample *s, const struct vh_stats *st)
{
    size_t off = 0;
    buf[0] = '\0';
    for (int i = 0; i < VH_PINS; i++) {
        const struct vh_pin *p = &s->pin[i];
        if (p->valid)
            appendf(buf, n, &off, "P%d %5.2fA %5.2fV  ", i + 1, p->ma / 1000.0, p->mv / 1000.0);
        else
            appendf(buf, n, &off, "P%d   --     --    ", i + 1);
    }
    appendf(buf, n, &off, "| total %5.2fA %4.0fW", st->total_ma / 1000.0, st->total_mw / 1000.0);
    if (st->spread_pct >= 0)
        appendf(buf, n, &off, " spread %d%%", st->spread_pct);
}

void vh_format_reason(char *buf, size_t n, const struct vh_config *cfg, const struct vh_sample *s,
                      const struct vh_verdict *v)
{
    size_t off = 0;
    buf[0] = '\0';
    unsigned pins = v->trip_pins ? v->trip_pins : v->warn_pins;
    double limit = (v->trip_pins ? cfg->trip_ma : cfg->warn_ma) / 1000.0;
    for (int i = 0; i < VH_PINS; i++)
        if (pins & (1u << i))
            appendf(buf, n, &off, "%spin %d at %.2f A (%s limit %.2f A)", off ? "; " : "", i + 1,
                    s->pin[i].ma / 1000.0, v->trip_pins ? "trip" : "warn", limit);
    if (v->imbalance_fired)
        appendf(buf, n, &off,
                "%simbalance: spread %d%% of average (limit %d%%), pin %d at %.2f A vs pin %d at "
                "%.2f A",
                off ? "; " : "", v->stats.spread_pct, cfg->imbalance_pct, v->stats.max_pin + 1,
                v->stats.max_ma / 1000.0, v->stats.min_pin + 1, v->stats.min_ma / 1000.0);
    if (!off)
        appendf(buf, n, &off, "within limits");
}
