/* Sensor access. Two back ends sit behind one open/read/close interface:
 *   i2c  the ITE IT8915FN on ASUS ROG Astral and Matrix cards, via /dev/i2c-N
 *   sim  six amp values read from a text file, for testing without the card
 * A new source (for example a hwmon driver) is one more case in sensor.c. */
#ifndef VH_SENSOR_H
#define VH_SENSOR_H

#include "config.h"
#include "sample.h"

#define VH_DATA_REG 0x80

struct vh_sensor {
    int kind;
    int fd;
    int bus, addr, method;
    char path[256];
    char desc[160]; /* human-readable, for logs */
};

/* 0 on success; -1 with a message in err. */
int vh_sensor_open(struct vh_sensor *s, const struct vh_config *cfg, char *err, size_t errlen);
/* 0 on success; -errno on a failed read. */
int vh_sensor_read(struct vh_sensor *s, struct vh_sample *out);
void vh_sensor_close(struct vh_sensor *s);

/* Raw block -> sample. Pure; the chip reports pins in reverse order. */
void vh_decode_block(const uint8_t raw[VH_BLOCK_LEN], struct vh_sample *out);
int vh_sample_valid_pins(const struct vh_sample *s);

/* Lower-level helpers used by --list and --probe. */
struct vh_i2c_bus {
    int num;
    char name[96];
    bool nvidia;
};
int vh_i2c_list(struct vh_i2c_bus *out, int max); /* sorted by number; returns count */
int vh_i2c_read_raw(int bus, int addr, int method, uint8_t raw[VH_BLOCK_LEN], char *err,
                    size_t errlen);

#endif
