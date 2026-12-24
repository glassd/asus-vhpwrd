/* Core data types shared by every module (and by any future front end). */
#ifndef VH_SAMPLE_H
#define VH_SAMPLE_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define VH_VERSION "0.1.0"

#define VH_PINS 6
#define VH_BLOCK_LEN (VH_PINS * 4) /* per pin: u16 mV, u16 mA, big-endian */

/* A pin reading outside this window is treated as a bad read, not a fault. */
#define VH_VALID_MIN_MV 10500
#define VH_VALID_MAX_MV 13500
#define VH_VALID_MAX_MA 40000

struct vh_pin {
    int32_t mv;
    int32_t ma;
    bool valid;
};

struct vh_sample {
    struct vh_pin pin[VH_PINS]; /* index 0 = pin 1 */
    struct timespec wall;       /* CLOCK_REALTIME at read time */
};

#endif
