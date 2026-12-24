/* Unit tests for decoding, rules and settings. No hardware needed. */
#include "config.h"
#include "rules.h"
#include "sensor.h"

#include <stdio.h>
#include <string.h>

static int failures, checks;

#define CHECK(cond)                                                      \
    do {                                                                 \
        checks++;                                                        \
        if (!(cond)) {                                                   \
            failures++;                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                \
    } while (0)

static struct vh_sample amps(double a1, double a2, double a3, double a4, double a5, double a6)
{
    double a[VH_PINS] = {a1, a2, a3, a4, a5, a6};
    struct vh_sample s;
    memset(&s, 0, sizeof(s));
    for (int i = 0; i < VH_PINS; i++) {
        s.pin[i].ma = (int32_t)(a[i] * 1000 + 0.5);
        s.pin[i].mv = 12000;
        s.pin[i].valid = true;
    }
    return s;
}

static void test_decode(void)
{
    uint8_t raw[VH_BLOCK_LEN];
    /* raw slot i holds pin 6-i: voltage 12000+i mV, current 1000*(i+1) mA */
    for (int i = 0; i < VH_PINS; i++) {
        int mv = 12000 + i, ma = 1000 * (i + 1);
        raw[i * 4 + 0] = (uint8_t)(mv >> 8);
        raw[i * 4 + 1] = (uint8_t)mv;
        raw[i * 4 + 2] = (uint8_t)(ma >> 8);
        raw[i * 4 + 3] = (uint8_t)ma;
    }
    struct vh_sample s;
    vh_decode_block(raw, &s);
    CHECK(s.pin[5].ma == 1000 && s.pin[5].mv == 12000); /* slot 0 -> pin 6 */
    CHECK(s.pin[0].ma == 6000 && s.pin[0].mv == 12005); /* slot 5 -> pin 1 */
    CHECK(vh_sample_valid_pins(&s) == VH_PINS);

    memset(raw, 0xff, sizeof(raw)); /* bus junk */
    vh_decode_block(raw, &s);
    CHECK(vh_sample_valid_pins(&s) == 0);
    memset(raw, 0x00, sizeof(raw));
    vh_decode_block(raw, &s);
    CHECK(vh_sample_valid_pins(&s) == 0);
}

static void test_overcurrent(void)
{
    struct vh_config c;
    vh_config_defaults(&c); /* warn 8.8, trip 9.2 x3 */
    struct vh_rules_state st = {0};
    struct vh_verdict v;

    struct vh_sample ok = amps(8, 8, 8, 8, 8, 8);
    struct vh_sample warn = amps(8, 8, 8.9, 8, 8, 8);
    struct vh_sample over = amps(8, 8, 8, 9.3, 8, 8);

    vh_rules_eval(&c, &st, &ok, &v);
    CHECK(v.level == VH_OK && v.warn_pins == 0);
    CHECK(v.stats.total_ma == 48000 && v.stats.total_mw == 576000 && v.stats.spread_pct == 0);

    vh_rules_eval(&c, &st, &warn, &v);
    CHECK(v.level == VH_WARN && v.warn_pins == (1u << 2) && v.trip_pins == 0);

    /* two over-limit samples: not yet a trip */
    vh_rules_eval(&c, &st, &over, &v);
    vh_rules_eval(&c, &st, &over, &v);
    CHECK(v.level == VH_WARN && v.over_pins == (1u << 3) && v.trip_pins == 0);
    /* a drop resets the count */
    vh_rules_eval(&c, &st, &ok, &v);
    vh_rules_eval(&c, &st, &over, &v);
    vh_rules_eval(&c, &st, &over, &v);
    CHECK(v.level == VH_WARN);
    /* third in a row trips */
    vh_rules_eval(&c, &st, &over, &v);
    CHECK(v.level == VH_TRIP && v.trip_pins == (1u << 3));

    /* exactly at the limit counts */
    memset(&st, 0, sizeof(st));
    struct vh_sample at = amps(8, 8, 8, 9.2, 8, 8);
    for (int i = 0; i < 3; i++)
        vh_rules_eval(&c, &st, &at, &v);
    CHECK(v.level == VH_TRIP);
}

static void test_invalid_reading(void)
{
    struct vh_config c;
    vh_config_defaults(&c);
    struct vh_rules_state st = {0};
    struct vh_verdict v;
    struct vh_sample over = amps(8, 8, 8, 9.5, 8, 8);
    struct vh_sample bad = over;
    bad.pin[3].valid = false;

    /* a bad read in the middle neither resets nor advances the count */
    vh_rules_eval(&c, &st, &over, &v);
    vh_rules_eval(&c, &st, &over, &v);
    vh_rules_eval(&c, &st, &bad, &v);
    CHECK(v.level == VH_OK && v.stats.valid_pins == 5 && v.stats.spread_pct == -1);
    vh_rules_eval(&c, &st, &over, &v);
    CHECK(v.level == VH_TRIP);

    /* bad reads alone never trip */
    memset(&st, 0, sizeof(st));
    for (int i = 0; i < 10; i++)
        vh_rules_eval(&c, &st, &bad, &v);
    CHECK(v.level == VH_OK);
}

static void test_imbalance(void)
{
    struct vh_config c;
    vh_config_defaults(&c); /* warn action, spread 50%, min total 15 A, 10 samples */
    struct vh_rules_state st = {0};
    struct vh_verdict v;

    /* one pin carrying nothing at moderate load: no pin near the limits */
    struct vh_sample dead = amps(5, 5, 5, 5, 5, 0);
    for (int i = 0; i < 9; i++)
        vh_rules_eval(&c, &st, &dead, &v);
    CHECK(v.imbalanced && !v.imbalance_fired && v.level == VH_OK);
    CHECK(v.stats.spread_pct == 120 && v.stats.min_pin == 5);
    vh_rules_eval(&c, &st, &dead, &v);
    CHECK(v.imbalance_fired && v.level == VH_WARN);

    /* same shape at idle: below the load floor, ignored */
    memset(&st, 0, sizeof(st));
    struct vh_sample idle = amps(1, 1, 1, 1, 1, 0);
    for (int i = 0; i < 20; i++)
        vh_rules_eval(&c, &st, &idle, &v);
    CHECK(!v.imbalanced && v.level == VH_OK);

    /* ordinary unevenness under load is not imbalance */
    struct vh_sample uneven = amps(7.0, 8.5, 8.0, 9.0, 7.5, 8.0); /* spread 25% */
    for (int i = 0; i < 20; i++)
        vh_rules_eval(&c, &st, &uneven, &v);
    CHECK(!v.imbalanced);

    /* poweroff action escalates to a trip; off disables */
    memset(&st, 0, sizeof(st));
    c.imbalance_action = VH_IMB_POWEROFF;
    for (int i = 0; i < 10; i++)
        vh_rules_eval(&c, &st, &dead, &v);
    CHECK(v.level == VH_TRIP && v.trip_pins == 0);

    memset(&st, 0, sizeof(st));
    c.imbalance_action = VH_IMB_OFF;
    for (int i = 0; i < 20; i++)
        vh_rules_eval(&c, &st, &dead, &v);
    CHECK(v.level == VH_OK && !v.imbalanced);
}

static void test_quiet(void)
{
    struct vh_config c;
    vh_config_defaults(&c); /* slow below 6 A */
    struct vh_rules_state st = {0};
    struct vh_verdict v;

    struct vh_sample idle = amps(0.8, 0.8, 0.8, 0.8, 0.8, 0.8);
    vh_rules_eval(&c, &st, &idle, &v);
    CHECK(vh_rules_quiet(&c, &v));

    struct vh_sample mid = amps(5.9, 5.0, 5.0, 5.0, 5.0, 5.0);
    vh_rules_eval(&c, &st, &mid, &v);
    CHECK(vh_rules_quiet(&c, &v));

    /* one hot pin is enough to watch closely, even with the rest idle */
    struct vh_sample one = amps(1, 1, 6.0, 1, 1, 1);
    vh_rules_eval(&c, &st, &one, &v);
    CHECK(!vh_rules_quiet(&c, &v));

    /* imbalance is watched closely from its first sample, before it fires */
    memset(&st, 0, sizeof(st));
    struct vh_sample dead = amps(5, 5, 5, 5, 5, 0);
    vh_rules_eval(&c, &st, &dead, &v);
    CHECK(v.level == VH_OK && !vh_rules_quiet(&c, &v));

    /* a bad reading is not quiet */
    struct vh_sample bad = idle;
    bad.pin[2].valid = false;
    memset(&st, 0, sizeof(st));
    vh_rules_eval(&c, &st, &bad, &v);
    CHECK(!vh_rules_quiet(&c, &v));

    /* disabled, or not slower than the normal interval: never quiet */
    vh_rules_eval(&c, &st, &idle, &v);
    c.slow_interval_ms = 0;
    CHECK(!vh_rules_quiet(&c, &v));
    c.slow_interval_ms = c.interval_ms;
    CHECK(!vh_rules_quiet(&c, &v));
}

static void test_config(void)
{
    struct vh_config c;
    char err[256];
    vh_config_defaults(&c);
    CHECK(vh_config_validate(&c, err, sizeof(err)) == 0);

    CHECK(vh_config_set(&c, "trip", "9.5", err, sizeof(err)) == 0 && c.trip_ma == 9500);
    CHECK(vh_config_set(&c, "interval", "0.25", err, sizeof(err)) == 0 && c.interval_ms == 250);
    CHECK(vh_config_set(&c, "bus", "3", err, sizeof(err)) == 0 && c.bus == 3);
    CHECK(vh_config_set(&c, "bus", "auto", err, sizeof(err)) == 0 && c.bus == -1);
    CHECK(vh_config_set(&c, "bus", "-1", err, sizeof(err)) != 0);
    CHECK(vh_config_set(&c, "addr", "0x2c", err, sizeof(err)) == 0 && c.addr == 0x2c);
    CHECK(vh_config_set(&c, "method", "rdwr", err, sizeof(err)) == 0 &&
          c.method == VH_METHOD_RDWR);
    CHECK(vh_config_set(&c, "dry_run", "yes", err, sizeof(err)) == 0 && c.dry_run == 1);
    CHECK(vh_config_set(&c, "imbalance_action", "poweroff", err, sizeof(err)) == 0 &&
          c.imbalance_action == VH_IMB_POWEROFF);

    CHECK(vh_config_set(&c, "nonsense", "1", err, sizeof(err)) != 0);
    CHECK(vh_config_set(&c, "trip", "abc", err, sizeof(err)) != 0);
    CHECK(vh_config_set(&c, "trip", "9.5x", err, sizeof(err)) != 0);
    CHECK(vh_config_set(&c, "trip", "500", err, sizeof(err)) != 0); /* out of range */
    CHECK(vh_config_set(&c, "trip_samples", "0", err, sizeof(err)) != 0);
    CHECK(vh_config_set(&c, "method", "magic", err, sizeof(err)) != 0);
    CHECK(c.trip_ma == 9500); /* failed sets leave the value alone */

    CHECK(vh_config_set(&c, "warn", "9.9", err, sizeof(err)) == 0);
    CHECK(vh_config_validate(&c, err, sizeof(err)) != 0); /* warn above trip */

    /* every setting has help text and a unique key */
    size_t n;
    const struct vh_setting *s = vh_settings(&n);
    for (size_t i = 0; i < n; i++) {
        CHECK(s[i].help && s[i].help[0]);
        for (size_t j = i + 1; j < n; j++)
            CHECK(strcmp(s[i].key, s[j].key) != 0);
    }
}

int main(void)
{
    test_decode();
    test_overcurrent();
    test_invalid_reading();
    test_imbalance();
    test_quiet();
    test_config();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
