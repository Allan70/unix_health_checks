/* crescosd - CresOS health check daemon */
#define _GNU_SOURCE
#include "health.h"

#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static volatile sig_atomic_t g_run = 1, g_reload = 0;
static bool g_foreground = false;

static void on_term(int s) { (void)s; g_run = 0; }
static void on_hup(int s)  { (void)s; g_reload = 1; }

/* ---------- logging ---------- */

static void logmsg(const char *lvl, const char *fmt, ...) {
    char path[512];
    cres_path(path, sizeof path, "crescos.log");

    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > 5 * 1024 * 1024) {   /* simple rotation */
        char old[528];
        snprintf(old, sizeof old, "%s.1", path);
        rename(path, old);
    }

    char ts[32];
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);

    FILE *f = fopen(path, "a");
    FILE *outs[2] = { f, g_foreground ? stderr : NULL };
    for (int i = 0; i < 2; i++) {
        if (!outs[i]) continue;
        va_list ap;
        va_start(ap, fmt);
        fprintf(outs[i], "%s [%s] ", ts, lvl);
        vfprintf(outs[i], fmt, ap);
        fputc('\n', outs[i]);
        va_end(ap);
    }
    if (f) fclose(f);
}

static void alert(const config_t *c, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    logmsg("ALERT", "%s", msg);

    if (c->alert_cmd[0]) {                       /* fire and forget; SIGCHLD is ignored */
        pid_t p = fork();
        if (p == 0) {
            setenv("CRESOS_ALERT", msg, 1);
            execl("/bin/sh", "sh", "-c", c->alert_cmd, (char *)NULL);
            _exit(127);
        }
    }
}

/* ---------- daemon plumbing ---------- */

static void daemonize(void) {
    pid_t p = fork();
    if (p < 0) exit(EXIT_FAILURE);
    if (p > 0) _exit(EXIT_SUCCESS);

    if (setsid() < 0) exit(EXIT_FAILURE);

    p = fork();                                   /* never reacquire a controlling tty */
    if (p < 0) exit(EXIT_FAILURE);
    if (p > 0) _exit(EXIT_SUCCESS);

    umask(027);
    if (chdir("/") < 0) exit(EXIT_FAILURE);

    int fd = open("/dev/null", O_RDWR);           /* keep 0,1,2 valid */
    if (fd >= 0) {
        dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
        if (fd > 2) close(fd);
    }
    long max = sysconf(_SC_OPEN_MAX);
    if (max < 0 || max > 4096) max = 4096;
    for (int i = 3; i < max; i++) close(i);
}

static void write_pidfile(void) {
    char p[512];
    cres_path(p, sizeof p, "crescosd.pid");
    FILE *f = fopen(p, "w");
    if (f) { fprintf(f, "%d\n", getpid()); fclose(f); }
}

static void write_status(const config_t *c, const metrics_t *m) {
    char path[512], tmp[528];
    cres_path(path, sizeof path, "status.txt");
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "Interval  : %ds\n", c->interval);
    print_report(f, c, m);
    fclose(f);
    rename(tmp, path);                            /* atomic: readers never see half a file */
}

static void reload_config(config_t *cfg, const char *path) {
    config_t n;
    config_defaults(&n);
    if (config_load(&n, path) != 0) {
        logmsg("WARN", "reload failed: cannot read %s", path);
        return;
    }
    for (int i = 0; i < n.nservices; i++)         /* keep state of unchanged services */
        for (int j = 0; j < cfg->nservices; j++) {
            service_t *a = &n.services[i], *b = &cfg->services[j];
            if (!strcmp(a->name, b->name) && !strcmp(a->host, b->host) && a->port == b->port) {
                a->up = b->up; a->known = b->known; a->fails = b->fails;
                a->latency_ms = b->latency_ms;
            }
        }
    *cfg = n;
    logmsg("INFO", "config reloaded (%d services)", cfg->nservices);
}

/* ---------- checks ---------- */

static void check_threshold(const config_t *c, const char *name, double v, double lim, bool *hot) {
    if (v >= lim && !*hot) {
        *hot = true;
        alert(c, "%s at %.1f%% (limit %.0f%%)", name, v, lim);
    } else if (v < lim && *hot) {
        *hot = false;
        logmsg("INFO", "%s back to normal (%.1f%%)", name, v);
    }
}

static void check_services(config_t *c) {
    for (int i = 0; i < c->nservices && g_run; i++) {
        service_t *s = &c->services[i];
        bool was_down = s->fails >= c->fail_threshold;

        if (service_probe(s)) {
            if (was_down)
                alert(c, "RECOVERED: %s (%s:%d) is back up", s->name, s->host, s->port);
            s->fails = 0;
        } else {
            s->fails++;
            if (s->fails == c->fail_threshold)
                alert(c, "DOWN: %s (%s:%d) failed %d consecutive checks",
                      s->name, s->host, s->port, s->fails);
        }
    }
}

/* ---------- main ---------- */

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--foreground")) g_foreground = true;
        else {
            fprintf(stderr, "Usage: %s [-f|--foreground]\n", argv[0]);
            return strcmp(argv[i], "-h") && strcmp(argv[i], "--help");
        }
    }

    cres_dir_init();
    if (mkdir_p(cres_dir(), 0750) != 0) {
        perror("cannot create state directory");
        return EXIT_FAILURE;
    }

    char cfgpath[512];
    cres_path(cfgpath, sizeof cfgpath, "crescos.conf");
    config_t cfg;
    config_defaults(&cfg);
    if (config_load(&cfg, cfgpath) != 0)
        fprintf(stderr, "No config at %s, using defaults (run: crescli install)\n", cfgpath);

    pid_t other = daemon_pid();
    if (other) {
        fprintf(stderr, "crescosd already running (pid %d)\n", other);
        return EXIT_FAILURE;
    }

    if (!g_foreground) daemonize();
    write_pidfile();

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);                     /* no SA_RESTART: signals wake sleep() */
    sa.sa_handler = on_term; sigaction(SIGTERM, &sa, NULL); sigaction(SIGINT, &sa, NULL);
    sa.sa_handler = on_hup;  sigaction(SIGHUP, &sa, NULL);
    signal(SIGCHLD, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    logmsg("INFO", "crescosd started (pid %d, %d services, every %ds)",
           getpid(), cfg.nservices, cfg.interval);

    cpu_stat_t prev = {0, 0};
    cpu_sample(&prev);
    sleep(1);                                     /* gives the first CPU reading a real interval */

    bool cpu_hot = false, mem_hot = false, disk_hot = false;

    while (g_run) {
        if (g_reload) { g_reload = 0; reload_config(&cfg, cfgpath); }

        metrics_t m;
        collect_metrics(&m, &prev, &cfg);
        check_threshold(&cfg, "CPU",    m.cpu_pct,  cfg.cpu_warn,  &cpu_hot);
        check_threshold(&cfg, "Memory", m.mem_pct,  cfg.mem_warn,  &mem_hot);
        check_threshold(&cfg, "Disk",   m.disk_pct, cfg.disk_warn, &disk_hot);
        check_services(&cfg);
        write_status(&cfg, &m);

        if (g_run && !g_reload) sleep(cfg.interval);
    }

    logmsg("INFO", "crescosd stopping");
    char pp[512];
    cres_path(pp, sizeof pp, "crescosd.pid");
    unlink(pp);
    return EXIT_SUCCESS;
}
