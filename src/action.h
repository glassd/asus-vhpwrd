/* What happens on a trip, plus logging. Kept apart from the rules so other
 * responses (notifications, a status feed for a UI) can be added here. */
#ifndef VH_ACTION_H
#define VH_ACTION_H

#include "config.h"
#include "sample.h"

#include <syslog.h> /* LOG_* priorities */

void vh_log_init(void);
void vh_log(int prio, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* Writes a report with the reason and the recent samples (oldest first).
 * Returns 0 and the path written in path_out, or -1. */
int vh_write_trip_log(const struct vh_config *cfg, const char *reason,
                      const struct vh_sample *hist, int count, char *path_out, size_t path_len);

/* Clean shutdown: trip_command, then built-in fallbacks, then hard power-off. */
void vh_poweroff(const struct vh_config *cfg);
/* Immediate power cut via the kernel, after sync. No clean shutdown. */
void vh_force_off(const struct vh_config *cfg);

#endif
