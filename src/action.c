#include "action.h"
#include "rules.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <unistd.h>

static int under_journal;

void vh_log_init(void)
{
    /* systemd sets JOURNAL_STREAM for services; it adds its own timestamps
     * and understands the "<N>" priority prefix. */
    under_journal = getenv("JOURNAL_STREAM") != NULL;
    setvbuf(stderr, NULL, _IOLBF, 0);
}

void vh_log(int prio, const char *fmt, ...)
{
    static const char *const names[] = {"EMERG", "ALERT", "CRIT", "ERROR",
                                        "WARN",  "NOTICE", "INFO", "DEBUG"};
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    if (under_journal) {
        fprintf(stderr, "<%d>%s\n", prio, msg);
    } else {
        char ts[32];
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
        fprintf(stderr, "%s %-6s %s\n", ts, names[prio & 7], msg);
    }
}

int vh_write_trip_log(const struct vh_config *cfg, const char *reason,
                      const struct vh_sample *hist, int count, char *path_out, size_t path_len)
{
    char ts[32];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y%m%d-%H%M%S", &tm);
    snprintf(path_out, path_len, "%s/asus-vhpwrd-trip-%s.log", cfg->trip_log_dir, ts);

    FILE *f = fopen(path_out, "w");
    if (!f)
        return -1;
    fprintf(f, "asus-vhpwrd %s trip report\n", VH_VERSION);
    fprintf(f, "time:   %s\n", ts);
    fprintf(f, "reason: %s\n", reason);
    fprintf(f, "limits: warn %.2f A, trip %.2f A for %d samples, interval %.2f s%s\n",
            cfg->warn_ma / 1000.0, cfg->trip_ma / 1000.0, cfg->trip_samples,
            cfg->interval_ms / 1000.0, cfg->dry_run ? " (dry run)" : "");
    fprintf(f, "\nlast %d samples, oldest first:\n", count);
    for (int i = 0; i < count; i++) {
        char line[400], hms[16];
        struct vh_stats st;
        vh_sample_stats(&hist[i], &st);
        vh_format_sample(line, sizeof(line), &hist[i], &st);
        localtime_r(&hist[i].wall.tv_sec, &tm);
        strftime(hms, sizeof(hms), "%H:%M:%S", &tm);
        fprintf(f, "%s.%03ld  %s\n", hms, hist[i].wall.tv_nsec / 1000000, line);
    }
    int rc = ferror(f) ? -1 : 0;
    if (fclose(f) != 0)
        rc = -1;
    return rc;
}

static int run_shell(const char *cmd)
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void vh_force_off(const struct vh_config *cfg)
{
    if (cfg->dry_run) {
        vh_log(LOG_CRIT, "DRY RUN: would cut power now without a clean shutdown");
        return;
    }
    sync();
    vh_log(LOG_EMERG, "cutting power now");
    if (reboot(RB_POWER_OFF) < 0)
        vh_log(LOG_EMERG, "POWER-OFF FAILED (%s): switch the machine off by hand NOW",
               strerror(errno));
}

void vh_poweroff(const struct vh_config *cfg)
{
    if (cfg->dry_run) {
        vh_log(LOG_CRIT, "DRY RUN: would run \"%s\" now; continuing instead", cfg->trip_command);
        return;
    }
    sync(); /* can take a while on a busy disk; a dry run must not wait for it */
    const char *cmds[] = {cfg->trip_command, "systemctl poweroff", "shutdown -h now", "poweroff"};
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        if (!cmds[i][0] || (i > 0 && strcmp(cmds[i], cmds[0]) == 0))
            continue;
        int rc = run_shell(cmds[i]);
        if (rc == 0) {
            vh_log(LOG_CRIT, "ran \"%s\"", cmds[i]);
            return;
        }
        vh_log(LOG_ERR, "\"%s\" failed (exit %d)", cmds[i], rc);
    }
    vh_force_off(cfg);
}
