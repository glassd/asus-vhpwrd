/* asus-vhpwrd: per-pin current guard for the 12V-2x6 connector on ASUS ROG
 * Astral and Matrix cards. Reads the on-card monitoring chip and powers the machine off
 * if a pin carries too much current for too long.
 *
 * Layout: sensor.c reads, rules.c decides, action.c responds, config.c holds
 * the settings table. This file is only the command line and the loop. */
#include "action.h"
#include "config.h"
#include "rules.h"
#include "sensor.h"

#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum mode { MODE_RUN, MODE_LIST, MODE_PROBE, MODE_ONCE, MODE_WATCH, MODE_PRINT_CONFIG };

static volatile sig_atomic_t g_stop;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Sleep until the next tick on a fixed cadence. Returns early on a signal. */
static void wait_tick(struct timespec *next, int interval_ms)
{
    next->tv_sec += interval_ms / 1000;
    next->tv_nsec += (long)(interval_ms % 1000) * 1000000L;
    if (next->tv_nsec >= 1000000000L) {
        next->tv_sec++;
        next->tv_nsec -= 1000000000L;
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec > next->tv_sec || (now.tv_sec == next->tv_sec && now.tv_nsec > next->tv_nsec))
        *next = now; /* fell behind (slow read, suspend): do not try to catch up */
    else
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, next, NULL);
}

/* ---- recent-sample history, dumped into the trip report ---------------- */

#define HIST 32
static struct vh_sample hist[HIST];
static int hist_count, hist_next;

static void hist_push(const struct vh_sample *s)
{
    hist[hist_next] = *s;
    hist_next = (hist_next + 1) % HIST;
    if (hist_count < HIST)
        hist_count++;
}

static int hist_ordered(struct vh_sample out[HIST])
{
    int start = (hist_next - hist_count + HIST) % HIST;
    for (int i = 0; i < hist_count; i++)
        out[i] = hist[(start + i) % HIST];
    return hist_count;
}

/* ---- periodic summary: proof of life for unattended runs --------------- */

struct summary {
    int64_t since;
    unsigned reads, failed;
    int32_t peak_ma, peak_total_ma;
    int peak_pin, peak_spread; /* spread counted only above the imbalance load floor */
};

static void summary_reset(struct summary *s, int64_t now)
{
    memset(s, 0, sizeof(*s));
    s->since = now;
    s->peak_pin = s->peak_spread = -1;
}

static void summary_add(struct summary *s, const struct vh_config *cfg, const struct vh_stats *st)
{
    s->reads++;
    if (st->max_pin >= 0 && (s->peak_pin < 0 || st->max_ma > s->peak_ma)) {
        s->peak_ma = st->max_ma;
        s->peak_pin = st->max_pin;
    }
    if (st->total_ma > s->peak_total_ma)
        s->peak_total_ma = st->total_ma;
    if (st->total_ma >= cfg->imbalance_min_total_ma && st->spread_pct > s->peak_spread)
        s->peak_spread = st->spread_pct;
}

static void summary_log(const struct summary *s, int64_t now)
{
    char spread[64] = "no load high enough to judge spread";
    if (s->peak_spread >= 0)
        snprintf(spread, sizeof(spread), "peak spread under load %d%%", s->peak_spread);
    if (s->peak_pin < 0)
        vh_log(LOG_WARNING, "last %lld min: no usable readings, %u failed reads",
               (long long)((now - s->since + 30000) / 60000), s->failed);
    else
        vh_log(LOG_INFO,
               "last %lld min: %u readings, %u failed; peak pin %d at %.2f A, peak total %.2f A, %s",
               (long long)((now - s->since + 30000) / 60000), s->reads, s->failed, s->peak_pin + 1,
               s->peak_ma / 1000.0, s->peak_total_ma / 1000.0, spread);
}

/* ---- the guard loop ---------------------------------------------------- */

static int run_guard(const struct vh_config *cfg)
{
    static const char *const imb[] = {"off", "warn", "poweroff"};
    struct vh_sensor sensor;
    struct vh_rules_state state = {0};
    bool is_open = false, warn_active = false;
    int fails = 0;
    int64_t open_logged = -1, fail_logged = -1, invalid_logged = -1;
    int64_t warn_logged = -1, warn_seen = -1, tripped_at = -1;
    struct timespec next;
    char err[256], line[400], reason[400], slow[80] = "";

    if (cfg->slow_interval_ms > cfg->interval_ms)
        snprintf(slow, sizeof(slow), " (%.2f s while all pins are below %.2f A)",
                 cfg->slow_interval_ms / 1000.0, cfg->slow_below_ma / 1000.0);
    vh_log(LOG_NOTICE,
           "asus-vhpwrd %s: warn %.2f A, trip %.2f A for %d samples, imbalance %s, every %.2f s%s%s",
           VH_VERSION, cfg->warn_ma / 1000.0, cfg->trip_ma / 1000.0, cfg->trip_samples,
           imb[cfg->imbalance_action], cfg->interval_ms / 1000.0, slow,
           cfg->dry_run ? ", DRY RUN (will not power off)" : "");
    if (!cfg->dry_run && geteuid() != 0)
        vh_log(LOG_WARNING, "not running as root: the power-off on a trip may be refused");

    struct summary sum;
    summary_reset(&sum, now_ms());

    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!g_stop) {
        int64_t now = now_ms();

        if (cfg->summary_interval_s > 0 &&
            now - sum.since >= (int64_t)cfg->summary_interval_s * 1000) {
            summary_log(&sum, now);
            summary_reset(&sum, now);
        }

        if (!is_open) {
            if (vh_sensor_open(&sensor, cfg, err, sizeof(err)) < 0) {
                if (open_logged < 0 || now - open_logged >= 60000) {
                    vh_log(LOG_ERR, "NOT MONITORING: %s (retrying every 5 s)", err);
                    open_logged = now;
                }
                wait_tick(&next, 5000);
                continue;
            }
            is_open = true;
            fails = 0;
            open_logged = -1;
            vh_log(LOG_NOTICE, "monitoring %s", sensor.desc);
        }

        struct vh_sample smp;
        int rc = vh_sensor_read(&sensor, &smp);
        if (rc < 0) {
            fails++;
            sum.failed++;
            if (fails == 1 || now - fail_logged >= 60000) {
                vh_log(LOG_WARNING, "read failed: %s", strerror(-rc));
                fail_logged = now;
            }
            if (fails >= 5) { /* the bus may have gone away (driver reload): start over */
                vh_sensor_close(&sensor);
                is_open = false;
            }
            wait_tick(&next, cfg->interval_ms);
            continue;
        }
        if (fails) {
            vh_log(LOG_NOTICE, "readings resumed after %d failed read(s)", fails);
            fails = 0;
        }

        struct vh_verdict v;
        hist_push(&smp);
        vh_rules_eval(cfg, &state, &smp, &v);
        summary_add(&sum, cfg, &v.stats);

        if (v.stats.valid_pins < VH_PINS && (invalid_logged < 0 || now - invalid_logged >= 60000)) {
            vh_format_sample(line, sizeof(line), &smp, &v.stats);
            vh_log(LOG_WARNING, "%d of %d pin readings are implausible and ignored: %s",
                   VH_PINS - v.stats.valid_pins, VH_PINS, line);
            invalid_logged = now;
        }

        if (v.level == VH_TRIP) {
            if (tripped_at < 0) {
                struct vh_sample ordered[HIST];
                char path[400];
                vh_format_reason(reason, sizeof(reason), cfg, &smp, &v);
                vh_format_sample(line, sizeof(line), &smp, &v.stats);
                vh_log(LOG_CRIT, "TRIP: %s", reason);
                vh_log(LOG_CRIT, "%s", line);
                if (vh_write_trip_log(cfg, reason, ordered, hist_ordered(ordered), path,
                                      sizeof(path)) == 0)
                    vh_log(LOG_CRIT, "trip report written to %s", path);
                else
                    vh_log(LOG_ERR, "could not write trip report %s: %s", path, strerror(errno));
                vh_poweroff(cfg);
                tripped_at = now;
            } else if (cfg->force_off_after_s > 0 &&
                       now - tripped_at >= (int64_t)cfg->force_off_after_s * 1000) {
                vh_log(LOG_CRIT, "fault still present %d s after the trip", cfg->force_off_after_s);
                vh_force_off(cfg);
                tripped_at = now;
            }
        } else {
            if (tripped_at >= 0) {
                vh_log(LOG_NOTICE, "trip condition cleared");
                tripped_at = -1;
            }
            if (v.level == VH_WARN) {
                warn_seen = now;
                if (!warn_active || now - warn_logged >= (int64_t)cfg->log_interval_s * 1000) {
                    vh_format_reason(reason, sizeof(reason), cfg, &smp, &v);
                    vh_format_sample(line, sizeof(line), &smp, &v.stats);
                    vh_log(LOG_WARNING, "%s", reason);
                    vh_log(LOG_WARNING, "%s", line);
                    warn_logged = now;
                    warn_active = true;
                }
            } else if (warn_active && now - warn_seen >= (int64_t)cfg->log_interval_s * 1000) {
                vh_log(LOG_NOTICE, "readings back within limits");
                warn_active = false;
            }
        }

        wait_tick(&next, vh_rules_quiet(cfg, &v) ? cfg->slow_interval_ms : cfg->interval_ms);
    }

    if (is_open)
        vh_sensor_close(&sensor);
    vh_log(LOG_NOTICE, "stopped");
    return 0;
}

/* ---- one-shot and diagnostic modes ------------------------------------- */

static int run_list(void)
{
    struct vh_i2c_bus buses[64];
    int n = vh_i2c_list(buses, 64);
    if (n == 0) {
        fprintf(stderr, "no I2C adapters found under /sys/bus/i2c/devices\n");
        return 1;
    }
    for (int i = 0; i < n; i++)
        printf("i2c-%-3d %s%s\n", buses[i].num, buses[i].name,
               buses[i].nvidia ? "   <- candidate" : "");
    return 0;
}

static int run_probe(const struct vh_config *cfg)
{
    struct vh_i2c_bus buses[64];
    int n = vh_i2c_list(buses, 64), shown = 0, found = 0;
    for (int i = 0; i < n; i++) {
        if (cfg->bus >= 0 ? buses[i].num != cfg->bus : !buses[i].nvidia)
            continue;
        shown++;
        printf("i2c-%d (%s), address 0x%02x\n", buses[i].num, buses[i].name, cfg->addr);
        for (int m = 0; m < VH_METHOD_COUNT; m++) {
            uint8_t raw[VH_BLOCK_LEN];
            char err[200];
            printf("  %-5s ", vh_method_names[m]);
            if (vh_i2c_read_raw(buses[i].num, cfg->addr, m, raw, err, sizeof(err)) < 0) {
                printf("failed: %s\n", err);
                continue;
            }
            struct vh_sample smp;
            vh_decode_block(raw, &smp);
            int valid = vh_sample_valid_pins(&smp);
            found += valid == VH_PINS;
            printf("%d/%d plausible ", valid, VH_PINS);
            for (int b = 0; b < VH_BLOCK_LEN; b++)
                printf("%s%02x", b % 4 ? "" : " ", raw[b]);
            printf("\n");
        }
    }
    if (!shown) {
        fprintf(stderr, "no matching I2C adapter; try --list\n");
        return 1;
    }
    printf(found ? "\nA line with %d/%d plausible is a usable bus and method.\n"
                 : "\nNo bus returned %d/%d plausible readings. That is expected on any card other\n"
                   "than an ASUS ROG Astral or Matrix: other cards have no per-pin sensor.\n",
           VH_PINS, VH_PINS);
    return found ? 0 : 1;
}

static int run_once(const struct vh_config *cfg)
{
    struct vh_sensor sensor;
    struct vh_sample smp;
    struct vh_stats st;
    char err[256];
    if (vh_sensor_open(&sensor, cfg, err, sizeof(err)) < 0) {
        fprintf(stderr, "asus-vhpwrd: %s\n", err);
        return 1;
    }
    int rc = vh_sensor_read(&sensor, &smp);
    if (rc < 0) {
        fprintf(stderr, "asus-vhpwrd: read failed: %s\n", strerror(-rc));
        return 1;
    }
    vh_sample_stats(&smp, &st);
    printf("%s\n\nPin   Current   Voltage\n", sensor.desc);
    for (int i = 0; i < VH_PINS; i++) {
        const struct vh_pin *p = &smp.pin[i];
        if (!p->valid)
            printf(" %d    implausible reading (%d mA, %d mV)\n", i + 1, p->ma, p->mv);
        else
            printf(" %d   %6.2f A  %6.2f V%s\n", i + 1, p->ma / 1000.0, p->mv / 1000.0,
                   p->ma >= cfg->trip_ma ? "   AT OR ABOVE TRIP LIMIT"
                   : p->ma >= cfg->warn_ma ? "   above warn limit" : "");
    }
    printf("\nTotal %6.2f A  %.0f W", st.total_ma / 1000.0, st.total_mw / 1000.0);
    if (st.spread_pct >= 0)
        printf("   spread %d%% of average", st.spread_pct);
    printf("\n");
    vh_sensor_close(&sensor);
    return 0;
}

static int run_watch(const struct vh_config *cfg)
{
    struct vh_sensor sensor;
    char err[256], line[400], hms[16];
    if (vh_sensor_open(&sensor, cfg, err, sizeof(err)) < 0) {
        fprintf(stderr, "asus-vhpwrd: %s\n", err);
        return 1;
    }
    fprintf(stderr, "%s (Ctrl-C to stop)\n", sensor.desc);
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!g_stop) {
        struct vh_sample smp;
        struct vh_stats st;
        int rc = vh_sensor_read(&sensor, &smp);
        if (rc < 0) {
            printf("read failed: %s\n", strerror(-rc));
        } else {
            struct tm tm;
            localtime_r(&smp.wall.tv_sec, &tm);
            strftime(hms, sizeof(hms), "%H:%M:%S", &tm);
            vh_sample_stats(&smp, &st);
            vh_format_sample(line, sizeof(line), &smp, &st);
            printf("%s  %s\n", hms, line);
        }
        fflush(stdout);
        wait_tick(&next, cfg->interval_ms);
    }
    vh_sensor_close(&sensor);
    return 0;
}

static void usage(FILE *out)
{
    fprintf(out,
            "asus-vhpwrd %s - per-pin 12V-2x6 connector guard for ASUS ROG Astral and Matrix cards\n"
            "\n"
            "Usage: asus-vhpwrd [options]            run the guard (default)\n"
            "       asus-vhpwrd --once               print one reading and exit\n"
            "       asus-vhpwrd --watch              print a reading every interval\n"
            "       asus-vhpwrd --list               list I2C adapters\n"
            "       asus-vhpwrd --probe              try every read method on the candidate buses\n"
            "       asus-vhpwrd --print-config       print the effective settings as a config file\n"
            "\n"
            "Options:\n"
            "  -c, --config FILE    settings file (default: %s if it exists)\n"
            "  -o, --set KEY=VALUE  override one setting; may be repeated\n"
            "  -n, --dry-run        log instead of powering off (same as -o dry_run=true)\n"
            "  -h, --help           this text\n"
            "  -V, --version        version\n"
            "\n"
            "Every setting and its meaning is listed by --print-config.\n",
            VH_VERSION, VH_DEFAULT_CONFIG);
}

int main(int argc, char **argv)
{
    static const struct option longopts[] = {
        {"config", required_argument, NULL, 'c'},
        {"set", required_argument, NULL, 'o'},
        {"dry-run", no_argument, NULL, 'n'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {"list", no_argument, NULL, 'L'},
        {"probe", no_argument, NULL, 'P'},
        {"once", no_argument, NULL, '1'},
        {"watch", no_argument, NULL, 'W'},
        {"print-config", no_argument, NULL, 'C'},
        {0},
    };
    enum mode mode = MODE_RUN;
    const char *config_path = NULL;
    char *overrides[64];
    int n_overrides = 0, opt;
    bool dry_run = false;

    while ((opt = getopt_long(argc, argv, "c:o:nhV", longopts, NULL)) != -1) {
        switch (opt) {
        case 'c': config_path = optarg; break;
        case 'o':
            if (n_overrides == 64) {
                fprintf(stderr, "asus-vhpwrd: too many -o options\n");
                return 2;
            }
            overrides[n_overrides++] = optarg;
            break;
        case 'n': dry_run = true; break;
        case 'h': usage(stdout); return 0;
        case 'V': printf("asus-vhpwrd %s\n", VH_VERSION); return 0;
        case 'L': mode = MODE_LIST; break;
        case 'P': mode = MODE_PROBE; break;
        case '1': mode = MODE_ONCE; break;
        case 'W': mode = MODE_WATCH; break;
        case 'C': mode = MODE_PRINT_CONFIG; break;
        default: usage(stderr); return 2;
        }
    }
    if (optind < argc) {
        fprintf(stderr, "asus-vhpwrd: unexpected argument \"%s\"\n", argv[optind]);
        return 2;
    }

    /* Settings: defaults, then the file, then -o overrides in order. */
    struct vh_config cfg;
    char err[512];
    vh_config_defaults(&cfg);
    if (config_path || access(VH_DEFAULT_CONFIG, F_OK) == 0) {
        if (vh_config_load(&cfg, config_path ? config_path : VH_DEFAULT_CONFIG, err, sizeof(err))) {
            fprintf(stderr, "asus-vhpwrd: %s\n", err);
            return 2;
        }
    }
    for (int i = 0; i < n_overrides; i++) {
        char *eq = strchr(overrides[i], '=');
        if (!eq) {
            fprintf(stderr, "asus-vhpwrd: -o expects KEY=VALUE, got \"%s\"\n", overrides[i]);
            return 2;
        }
        *eq = '\0';
        if (vh_config_set(&cfg, overrides[i], eq + 1, err, sizeof(err))) {
            fprintf(stderr, "asus-vhpwrd: %s\n", err);
            return 2;
        }
    }
    if (dry_run)
        cfg.dry_run = 1;
    if (vh_config_validate(&cfg, err, sizeof(err))) {
        fprintf(stderr, "asus-vhpwrd: %s\n", err);
        return 2;
    }

    struct sigaction sa = {.sa_handler = on_signal}; /* no SA_RESTART: wake the sleep */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    switch (mode) {
    case MODE_LIST: return run_list();
    case MODE_PROBE: return run_probe(&cfg);
    case MODE_ONCE: return run_once(&cfg);
    case MODE_WATCH: return run_watch(&cfg);
    case MODE_PRINT_CONFIG: vh_config_print(&cfg, stdout); return 0;
    case MODE_RUN: break;
    }
    vh_log_init();
    return run_guard(&cfg);
}
