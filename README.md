# asus-vhpwrd

**For ASUS ROG Astral and ROG Matrix graphics cards.** A small Linux daemon
that watches the six 12 V pins of the card's 12V-2x6 (12VHPWR) power
connector, and powers the machine off if any pin carries too much current for
too long.

It depends on hardware that these ASUS cards have and ordinary cards do not:
an ITE IT8915FN chip that measures the voltage and current of every pin
separately. Other cards join the pins together on the board, so there is
nothing per-pin to read and `asus-vhpwrd` cannot work on them. On Windows,
ASUS GPU Tweak reads this chip. `asus-vhpwrd` reads it on Linux, in about
1,600 lines of C with no dependencies beyond libc and the kernel's `i2c-dev`
module.

> **Status:** early. Developed and tested on one card, an ROG Astral RTX 5090.
> It can power your machine off. Read [Safety](#safety) before enabling it.

## Supported hardware

`asus-vhpwrd` is for the ASUS cards that carry a per-pin sensor. It does
nothing useful without one.

| Card | Status |
|---|---|
| ASUS ROG Astral RTX 5090 | Tested (NVIDIA driver 620.85, kernel 7.4) |
| ASUS ROG Astral RTX 5080 | Reported to carry the same chip; not tested here |
| ASUS ROG Matrix RTX 4090 | Reported to carry the same chip; not tested here |
| Any other card | Not supported: there is no per-pin sensor to read |

"Reported" means another project lists the card as having the same chip.
`asus-vhpwrd --probe` shows whether your card answers; reports from Astral
5080 and Matrix owners are welcome.

Requirements:

- Linux with the NVIDIA proprietary driver (it provides the I2C adapters the
  chip sits on)
- the `i2c-dev` kernel module (the service loads it)
- a C compiler and `make`
- systemd, if you want it to run as a service

## Install

    make
    make test          # no card and no root needed; never powers anything off
    sudo make install
    sudo systemctl daemon-reload
    sudo systemctl enable --now asus-vhpwrd
    journalctl -u asus-vhpwrd -f

`make install` puts the binary in `/usr/local/bin`, a commented default config
in `/etc/asus-vhpwrd.conf` (an existing one is kept) and the unit in
`/etc/systemd/system`.

## Try it on your card first

None of these need root if your user can open `/dev/i2c-*`; otherwise use
`sudo`.

    asus-vhpwrd --list      # I2C adapters; NVIDIA ones are candidates
    asus-vhpwrd --probe     # which bus and read method answer
    asus-vhpwrd --once      # one reading
    asus-vhpwrd --watch     # a reading every interval
    asus-vhpwrd --dry-run   # the full guard, logging instead of powering off

To watch a trip happen without a fault, run dry with a limit below the idle
current:

    asus-vhpwrd --dry-run -o warn=0.3 -o trip=0.5 -o trip_log_dir=/tmp

Example `--once` output at idle:

    /dev/i2c-2 address 0x2b method block

    Pin   Current   Voltage
     1     0.76 A   12.07 V
     2     0.78 A   12.08 V
     3     0.78 A   12.08 V
     4     0.78 A   12.08 V
     5     0.80 A   12.08 V
     6     0.80 A   12.09 V

    Total   4.70 A  57 W   spread 5% of average

## What it does

| Rule | Default | Result |
|---|---|---|
| Any pin at or above `warn` | 8.8 A | warning in the log |
| Any pin at or above `trip` for `trip_samples` readings in a row | 9.2 A, 3 readings | trip report, then power off |
| Spread between highest and lowest pin at least `imbalance_spread` of the average, for `imbalance_samples` readings, while total current is at least `imbalance_min_total` | 50 %, 10 readings, 15 A | warning (`imbalance_action` can make it power off) |
| Fault still present `force_off_after` seconds after a trip | 30 s | immediate power cut, no clean shutdown |

Readings are taken every `interval` (0.5 s) while any pin is at or above
`slow_below` (6 A) or anything looks wrong, and every `slow_interval` (5 s)
otherwise. The price of the slow interval is that a fault starting from a
lightly loaded connector can take up to `slow_interval` longer to be seen.

A reading with a voltage outside 10.5 to 13.5 V or a current above 40 A is
treated as a bad read: it is logged, and it neither counts toward a trip nor
clears one. If the sensor cannot be read at all, the log says `NOT MONITORING`
and the daemon keeps retrying; it does not power off.

On a trip, the last 32 readings are written to
`<trip_log_dir>/asus-vhpwrd-trip-<time>.log` before the shutdown command runs.
Once an hour (`summary_interval`) it logs one line with the number of readings
and the peak values seen, as a record that it was working.

The imbalance rule is this project's own definition, not ASUS's.

## Settings

Settings live in `/etc/asus-vhpwrd.conf`, one `key = value` per line. Every key is
listed there with its default and a description.

    asus-vhpwrd --print-config          # the effective settings, with descriptions
    asus-vhpwrd -o trip=9.0 -o dry_run=true   # override any key on the command line

After editing the file: `sudo systemctl restart asus-vhpwrd`. A settings error
stops the service once instead of restart-looping.

## Resource use

Measured on the test card. Nearly all the CPU time is spent inside the NVIDIA
I2C driver, which busy-waits during each read (about 1 ms plus 0.14 ms per
byte), so what matters is how the chip is read and how often.

| Situation | CPU (one core) | Memory |
|---|---|---|
| Connector lightly loaded (reads every 5 s) | about 0.15% | 2.2 MB resident; 0.3 MB charged to the service by systemd |
| GPU at 600 W (reads every 0.5 s) | about 1% | same |

For comparison, reading the chip as 24 separate byte reads every 0.5 s costs
about 6 to 7% of a core, in C or in Python. `asus-vhpwrd` uses one block read
instead when it returns the same data as the byte reads (`method = auto`), and
falls back to byte reads when it does not.

## Example under full load

FurMark 2 (Vulkan, 3840x2160) on the test card, two minutes at 600 W board
power:

| Pin | 1 | 2 | 3 | 4 | 5 | 6 |
|---|---|---|---|---|---|---|
| Mean current | 8.07 A | 8.26 A | 8.38 A | 8.32 A | 8.59 A | 8.46 A |
| Peak current | 8.10 A | 8.32 A | 8.42 A | 8.36 A | 8.66 A | 8.50 A |

Total 50.1 A, spread 6% of average, connector voltage 11.93 V. A healthy
connector at the card's power limit sits around 8.6 A on its hottest pin,
which is why the default warning limit is 8.8 A.

If you test with FurMark under Wayland and the GPU does not reach full load,
the frame rate is being capped; start it with `__GL_SYNC_TO_VBLANK=0` set.

## Safety

- **It powers the machine off.** On a trip it runs `systemctl poweroff`
  (`trip_command`), and if the fault is still there 30 seconds later it cuts
  power without a clean shutdown. Unsaved work is lost. Use `dry_run = true`
  until you have seen your card's readings under your own heaviest load.
- **The limits are not a manufacturer specification.** They are defaults that
  suit the one card tested. Check them against your own readings.
- **It is a last line of defence, not a guarantee.** It only sees what the
  chip reports, about twice a second. It cannot protect against a fault the
  chip does not see or one that develops faster than that.
- It runs as root, because powering off needs it. It only ever reads from the
  chip; it never writes to the I2C bus.
- Provided without warranty; see [LICENSE](LICENSE).

## Uninstall

    sudo systemctl disable --now asus-vhpwrd
    sudo make uninstall
    sudo rm /etc/asus-vhpwrd.conf      # if you no longer want the settings

## How it is put together

| File | Role |
|---|---|
| `src/sample.h` | the reading types every module shares |
| `src/sensor.c` | reading: I2C back end, simulated back end, bus discovery |
| `src/rules.c` | deciding: pure functions, sample in, verdict out |
| `src/action.c` | responding: logging, trip report, power off |
| `src/config.c` | one table that defines every setting |
| `src/main.c` | command line and the loop |

Places to extend:

- **Display.** `rules.c` already produces per-sample figures (`vh_stats`) and
  text lines with no I/O. A status feed for a separate viewer is one call next
  to `hist_push()` in the loop in `main.c`.
- **Settings UI.** `vh_settings()` returns every key with its type, range,
  unit and help text, so a UI can build its form from the table.
- **Other responses** (desktop notification, throttling the GPU) belong in
  `action.c`, next to `vh_poweroff()`.
- **Other sensors** (a hwmon driver, another card) are one more back end in
  `sensor.c`.

`make test` runs the unit tests and then the whole guard loop against the
simulated sensor (`sensor = sim:/path/file`), in dry-run.

## Credits

The chip's register layout comes from the reverse engineering discussed in
LACT issue #906 and used by
[vhpwr-guard](https://github.com/eugeneoh04/vhpwr-guard), a Python watchdog
for the same chip. `asus-vhpwrd` is an independent implementation in C.

## Licence

MIT. See [LICENSE](LICENSE).
