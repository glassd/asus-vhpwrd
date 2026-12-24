#include "sensor.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/i2c-dev.h>
#include <linux/i2c.h>

enum { KIND_NONE, KIND_I2C, KIND_SIM };

/* ---- decoding ---------------------------------------------------------- */

void vh_decode_block(const uint8_t raw[VH_BLOCK_LEN], struct vh_sample *out)
{
    for (int i = 0; i < VH_PINS; i++) {
        const uint8_t *p = raw + i * 4;
        struct vh_pin *pin = &out->pin[VH_PINS - 1 - i];
        pin->mv = (p[0] << 8) | p[1];
        pin->ma = (p[2] << 8) | p[3];
        pin->valid = pin->mv >= VH_VALID_MIN_MV && pin->mv <= VH_VALID_MAX_MV &&
                     pin->ma <= VH_VALID_MAX_MA;
    }
}

int vh_sample_valid_pins(const struct vh_sample *s)
{
    int n = 0;
    for (int i = 0; i < VH_PINS; i++)
        n += s->pin[i].valid;
    return n;
}

/* ---- i2c --------------------------------------------------------------- */

static bool contains_nocase(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (strncasecmp(hay, needle, n) == 0)
            return true;
    return false;
}

static int bus_cmp(const void *a, const void *b)
{
    return ((const struct vh_i2c_bus *)a)->num - ((const struct vh_i2c_bus *)b)->num;
}

int vh_i2c_list(struct vh_i2c_bus *out, int max)
{
    DIR *d = opendir("/sys/bus/i2c/devices");
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while (n < max && (e = readdir(d))) {
        int num;
        char tail;
        if (sscanf(e->d_name, "i2c-%d%c", &num, &tail) != 1)
            continue;
        char path[300];
        snprintf(path, sizeof(path), "/sys/bus/i2c/devices/%s/name", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        struct vh_i2c_bus *b = &out[n];
        b->name[0] = '\0';
        if (fgets(b->name, sizeof(b->name), f))
            b->name[strcspn(b->name, "\n")] = '\0';
        fclose(f);
        b->num = num;
        b->nvidia = contains_nocase(b->name, "nvidia");
        n++;
    }
    closedir(d);
    qsort(out, n, sizeof(*out), bus_cmp);
    return n;
}

static int i2c_open(int bus, int addr, char *err, size_t errlen)
{
    char path[32];
    snprintf(path, sizeof(path), "/dev/i2c-%d", bus);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        snprintf(err, errlen, "%s: %s%s", path, strerror(errno),
                 errno == ENOENT ? " (is the i2c-dev module loaded?)" : "");
        return -1;
    }
    if (ioctl(fd, I2C_SLAVE, addr) < 0) {
        snprintf(err, errlen, "%s: address 0x%02x: %s%s", path, addr, strerror(errno),
                 errno == EBUSY ? " (a kernel driver already owns this chip)" : "");
        close(fd);
        return -1;
    }
    return fd;
}

static int i2c_read_block(int fd, int addr, int method, uint8_t raw[VH_BLOCK_LEN])
{
    union i2c_smbus_data data;
    struct i2c_smbus_ioctl_data args = {.read_write = I2C_SMBUS_READ, .data = &data};

    switch (method) {
    case VH_METHOD_BYTE:
        /* 24 separate reads: slow-looking, but the only method the chip is
         * known to answer on every card. Values are not latched as a set. */
        args.size = I2C_SMBUS_BYTE_DATA;
        for (int i = 0; i < VH_BLOCK_LEN; i++) {
            args.command = (uint8_t)(VH_DATA_REG + i);
            if (ioctl(fd, I2C_SMBUS, &args) < 0)
                return -errno;
            raw[i] = data.byte;
        }
        return 0;

    case VH_METHOD_BLOCK:
        args.size = I2C_SMBUS_I2C_BLOCK_DATA;
        args.command = VH_DATA_REG;
        data.block[0] = VH_BLOCK_LEN;
        if (ioctl(fd, I2C_SMBUS, &args) < 0)
            return -errno;
        if (data.block[0] != VH_BLOCK_LEN)
            return -EIO;
        memcpy(raw, data.block + 1, VH_BLOCK_LEN);
        return 0;

    case VH_METHOD_RDWR: {
        uint8_t reg = VH_DATA_REG;
        struct i2c_msg msgs[2] = {
            {.addr = (uint16_t)addr, .flags = 0, .len = 1, .buf = &reg},
            {.addr = (uint16_t)addr, .flags = I2C_M_RD, .len = VH_BLOCK_LEN, .buf = raw},
        };
        struct i2c_rdwr_ioctl_data xfer = {.msgs = msgs, .nmsgs = 2};
        if (ioctl(fd, I2C_RDWR, &xfer) < 0)
            return -errno;
        return 0;
    }
    }
    return -EINVAL;
}

int vh_i2c_read_raw(int bus, int addr, int method, uint8_t raw[VH_BLOCK_LEN], char *err,
                    size_t errlen)
{
    int fd = i2c_open(bus, addr, err, errlen);
    if (fd < 0)
        return -1;
    int rc = i2c_read_block(fd, addr, method, raw);
    close(fd);
    if (rc < 0) {
        snprintf(err, errlen, "%s", strerror(-rc));
        return -1;
    }
    return 0;
}

static bool plausible_read(int fd, int addr, int method, struct vh_sample *smp, int *rc)
{
    uint8_t raw[VH_BLOCK_LEN];
    *rc = i2c_read_block(fd, addr, method, raw);
    if (*rc < 0)
        return false;
    vh_decode_block(raw, smp);
    return vh_sample_valid_pins(smp) == VH_PINS;
}

/* Decide which read method to use on an open bus. Returns the method, or -1
 * if the chip is not usable there (*rc is then -errno, or 0 for "answered
 * with implausible data").
 *
 * "auto" prefers the single block read, which costs far less CPU inside the
 * NVIDIA I2C driver than 24 byte reads, but only when it agrees with the
 * byte reads that are known to work on every card. */
static int choose_method(int fd, int addr, int want, bool need_plausible, int *rc)
{
    struct vh_sample by_byte, by_block;
    if (want != VH_METHOD_AUTO) {
        bool ok = plausible_read(fd, addr, want, &by_byte, rc);
        return ok || (!need_plausible && *rc == 0) ? want : -1;
    }
    if (!plausible_read(fd, addr, VH_METHOD_BYTE, &by_byte, rc))
        return -1;
    int block_rc;
    if (plausible_read(fd, addr, VH_METHOD_BLOCK, &by_block, &block_rc)) {
        bool agree = true;
        for (int i = 0; i < VH_PINS; i++)
            if (abs(by_byte.pin[i].mv - by_block.pin[i].mv) > 250)
                agree = false;
        if (agree)
            return VH_METHOD_BLOCK;
    }
    return VH_METHOD_BYTE;
}

static int i2c_sensor_open(struct vh_sensor *s, const struct vh_config *cfg, char *err,
                           size_t errlen)
{
    s->addr = cfg->addr;
    s->fd = -1;

    if (cfg->bus >= 0) {
        int rc, fd = i2c_open(cfg->bus, cfg->addr, err, errlen);
        if (fd < 0)
            return -1;
        /* An explicit bus and method are trusted as long as the read works;
         * "auto" has to see plausible data to choose. */
        int method = choose_method(fd, cfg->addr, cfg->method, false, &rc);
        if (method < 0) {
            snprintf(err, errlen, "/dev/i2c-%d address 0x%02x method %s: %s", cfg->bus, cfg->addr,
                     vh_method_names[cfg->method],
                     rc < 0 ? strerror(-rc) : "the chip did not return plausible readings");
            close(fd);
            return -1;
        }
        s->fd = fd;
        s->bus = cfg->bus;
        s->method = method;
    } else {
        /* Auto-detect: the first NVIDIA adapter whose chip returns six
         * plausible pin readings. */
        struct vh_i2c_bus buses[64];
        int n = vh_i2c_list(buses, 64), candidates = 0;
        for (int i = 0; i < n && s->fd < 0; i++) {
            if (!buses[i].nvidia)
                continue;
            candidates++;
            char sub[160];
            int rc, fd = i2c_open(buses[i].num, cfg->addr, sub, sizeof(sub));
            if (fd < 0)
                continue;
            int method = choose_method(fd, cfg->addr, cfg->method, true, &rc);
            if (method < 0) {
                close(fd);
                continue;
            }
            s->fd = fd;
            s->bus = buses[i].num;
            s->method = method;
        }
        if (s->fd < 0) {
            if (candidates == 0)
                snprintf(err, errlen,
                         "no NVIDIA I2C adapters found (NVIDIA driver and i2c-dev module loaded?)");
            else
                snprintf(err, errlen,
                         "no monitoring chip answered at 0x%02x on %d NVIDIA I2C adapter(s) using "
                         "method \"%s\". asus-vhpwrd needs the per-pin sensor of an ASUS ROG "
                         "Astral or Matrix card; run with --probe for details",
                         cfg->addr, candidates, vh_method_names[cfg->method]);
            return -1;
        }
    }
    snprintf(s->desc, sizeof(s->desc), "/dev/i2c-%d address 0x%02x method %s", s->bus, s->addr,
             vh_method_names[s->method]);
    return 0;
}

/* ---- sim --------------------------------------------------------------- */

/* File format: six amp values (pin 1..6), optionally followed by six volt
 * values. Whitespace-separated. Re-read on every poll. */
static int sim_read(const char *path, struct vh_sample *out)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -errno;
    double v[VH_PINS * 2];
    int n = 0;
    while (n < VH_PINS * 2 && fscanf(f, "%lf", &v[n]) == 1)
        n++;
    fclose(f);
    if (n < VH_PINS)
        return -EIO;
    for (int i = 0; i < VH_PINS; i++) {
        struct vh_pin *pin = &out->pin[i];
        pin->ma = (int32_t)(v[i] * 1000.0 + 0.5);
        pin->mv = n >= VH_PINS * 2 ? (int32_t)(v[VH_PINS + i] * 1000.0 + 0.5) : 12000;
        pin->valid = pin->mv >= VH_VALID_MIN_MV && pin->mv <= VH_VALID_MAX_MV && pin->ma >= 0 &&
                     pin->ma <= VH_VALID_MAX_MA;
    }
    return 0;
}

/* ---- public ------------------------------------------------------------ */

int vh_sensor_open(struct vh_sensor *s, const struct vh_config *cfg, char *err, size_t errlen)
{
    memset(s, 0, sizeof(*s));
    s->fd = -1;
    if (strncmp(cfg->sensor, "sim:", 4) == 0) {
        snprintf(s->path, sizeof(s->path), "%s", cfg->sensor + 4);
        struct vh_sample probe;
        int rc = sim_read(s->path, &probe);
        if (rc < 0) {
            snprintf(err, errlen, "%s: %s", s->path,
                     rc == -EIO ? "need six amp values" : strerror(-rc));
            return -1;
        }
        s->kind = KIND_SIM;
        snprintf(s->desc, sizeof(s->desc), "simulated sensor %.120s", s->path);
        return 0;
    }
    if (i2c_sensor_open(s, cfg, err, errlen) < 0)
        return -1;
    s->kind = KIND_I2C;
    return 0;
}

int vh_sensor_read(struct vh_sensor *s, struct vh_sample *out)
{
    int rc = -EBADF;
    if (s->kind == KIND_I2C) {
        uint8_t raw[VH_BLOCK_LEN];
        rc = i2c_read_block(s->fd, s->addr, s->method, raw);
        if (rc == 0)
            vh_decode_block(raw, out);
    } else if (s->kind == KIND_SIM) {
        rc = sim_read(s->path, out);
    }
    if (rc == 0)
        clock_gettime(CLOCK_REALTIME, &out->wall);
    return rc;
}

void vh_sensor_close(struct vh_sensor *s)
{
    if (s->fd >= 0)
        close(s->fd);
    s->fd = -1;
    s->kind = KIND_NONE;
}
