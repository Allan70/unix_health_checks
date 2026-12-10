#define _GNU_SOURCE
#include "health.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

/* ---------- paths ---------- */

static char g_dir[256];

void cres_dir_init(void) {
    const char *env = getenv("CRESOS_DIR");
    if (env && *env)
        snprintf(g_dir, sizeof g_dir, "%s", env);
    else if (geteuid() == 0)
        snprintf(g_dir, sizeof g_dir, "/var/health_check");
    else {
        const char *h = getenv("HOME");
        snprintf(g_dir, sizeof g_dir, "%s/.local/state/crescos", h ? h : "/tmp");
    }
}

const char *cres_dir(void) { return g_dir; }

void cres_path(char *out, size_t n, const char *file) {
    snprintf(out, n, "%s/%s", g_dir, file);
}

int mkdir_p(const char *path, mode_t mode) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) return -1;
    return 0;
}

bool directory_exists(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool file_exists(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* ---------- config ---------- */

void config_defaults(config_t *c) {
    memset(c, 0, sizeof *c);
    c->interval = 30;
    c->fail_threshold = 3;
    c->cpu_warn = c->mem_warn = c->disk_warn = 90.0;
    snprintf(c->disk_path, sizeof c->disk_path, "/");
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

int config_load(config_t *c, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[768];
    while (fgets(line, sizeof line, f)) {
        char *l = trim(line);
        if (*l == '#' || *l == 0) continue;
        char *eq = strchr(l, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = trim(l), *v = trim(eq + 1);

        if      (!strcmp(k, "interval"))       c->interval = atoi(v);
        else if (!strcmp(k, "fail_threshold")) c->fail_threshold = atoi(v);
        else if (!strcmp(k, "cpu_warn"))       c->cpu_warn = atof(v);
        else if (!strcmp(k, "mem_warn"))       c->mem_warn = atof(v);
        else if (!strcmp(k, "disk_warn"))      c->disk_warn = atof(v);
        else if (!strcmp(k, "disk_path"))      snprintf(c->disk_path, sizeof c->disk_path, "%s", v);
        else if (!strcmp(k, "alert_cmd"))      snprintf(c->alert_cmd, sizeof c->alert_cmd, "%s", v);
        else if (!strcmp(k, "service") && c->nservices < MAX_SERVICES) {
            char name[NAME_LEN], host[128];
            int port;
            if (sscanf(v, "%63s %127s %d", name, host, &port) == 3 && port > 0 && port < 65536) {
                service_t *s = &c->services[c->nservices++];
                memset(s, 0, sizeof *s);
                snprintf(s->name, sizeof s->name, "%s", name);
                snprintf(s->host, sizeof s->host, "%s", host);
                s->port = port;
            }
        }
    }
    fclose(f);

    if (c->interval < 1) c->interval = 1;
    if (c->fail_threshold < 1) c->fail_threshold = 1;
    return 0;
}

int config_write_default(const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs(
        "# CresOS health daemon configuration\n"
        "# Reload without restarting:  crescli reload\n\n"
        "# Seconds between checks\n"
        "interval=30\n\n"
        "# Consecutive failed probes before a service is declared DOWN\n"
        "fail_threshold=3\n\n"
        "# Alert thresholds (percent)\n"
        "cpu_warn=90\n"
        "mem_warn=90\n"
        "disk_warn=90\n"
        "disk_path=/\n\n"
        "# Optional: command run on every alert; message is in $CRESOS_ALERT\n"
        "# alert_cmd=curl -s -d \"$CRESOS_ALERT\" https://ntfy.sh/your-topic\n"
        "# alert_cmd=echo \"$CRESOS_ALERT\" | mail -s 'CresOS alert' you@example.com\n\n"
        "# Services to watch (TCP connect check):  service=<name> <host> <port>\n"
        "service=nginx 127.0.0.1 80\n"
        "# service=myapp 127.0.0.1 3000\n", f);
    fclose(f);
    return 0;
}

/* ---------- metrics ---------- */

int cpu_sample(cpu_stat_t *s) {
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return -1;
    unsigned long long u, n, sy, id, io, ir, si, st;
    int r = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &u, &n, &sy, &id, &io, &ir, &si, &st);
    fclose(f);
    if (r < 8) return -1;
    s->idle  = id + io;
    s->total = u + n + sy + id + io + ir + si + st;
    return 0;
}

void collect_metrics(metrics_t *m, cpu_stat_t *prev, const config_t *c) {
    memset(m, 0, sizeof *m);
    m->ts = time(NULL);

    cpu_stat_t cur;
    if (cpu_sample(&cur) == 0) {
        unsigned long long dt = cur.total - prev->total, di = cur.idle - prev->idle;
        m->cpu_pct = dt ? 100.0 * (double)(dt - di) / (double)dt : 0.0;
        *prev = cur;
    }

    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[256];
        unsigned long long tot = 0, avail = 0;
        while (fgets(line, sizeof line, f)) {
            sscanf(line, "MemTotal: %llu kB", &tot);
            sscanf(line, "MemAvailable: %llu kB", &avail);
        }
        fclose(f);
        if (tot) m->mem_pct = 100.0 * (double)(tot - avail) / (double)tot;
    }

    struct statvfs vs;
    if (statvfs(c->disk_path, &vs) == 0) {
        unsigned long long used = vs.f_blocks - vs.f_bfree;
        unsigned long long denom = used + vs.f_bavail;
        if (denom) m->disk_pct = 100.0 * (double)used / (double)denom;
    }

    double l[3];
    if (getloadavg(l, 3) == 3) { m->load1 = l[0]; m->load5 = l[1]; m->load15 = l[2]; }

    f = fopen("/proc/uptime", "r");
    if (f) {
        double up;
        if (fscanf(f, "%lf", &up) == 1) m->uptime_s = (unsigned long long)up;
        fclose(f);
    }
}

/* ---------- probes ---------- */

bool check_tcp(const char *host, int port, int timeout_ms, double *latency_ms) {
    char ps[16];
    snprintf(ps, sizeof ps, "%d", port);

    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);

    bool ok = false;
    if (getaddrinfo(host, ps, &hints, &res) == 0) {
        for (struct addrinfo *ai = res; ai && !ok; ai = ai->ai_next) {
            int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (fd < 0) continue;
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);

            if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
                ok = true;
            } else if (errno == EINPROGRESS) {
                struct pollfd p = { fd, POLLOUT, 0 };
                int pr;
                do { pr = poll(&p, 1, timeout_ms); } while (pr < 0 && errno == EINTR);
                if (pr == 1) {
                    int err = 0;
                    socklen_t len = sizeof err;
                    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
                    ok = (err == 0);
                }
            }
            close(fd);
        }
        freeaddrinfo(res);
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    if (latency_ms)
        *latency_ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 +
                      (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    return ok;
}

bool service_probe(service_t *s) {
    s->up = check_tcp(s->host, s->port, 3000, &s->latency_ms);
    s->known = true;
    return s->up;
}

/* ---------- reporting ---------- */

int count_problems(const config_t *c, const metrics_t *m) {
    int n = 0;
    if (m->cpu_pct  >= c->cpu_warn)  n++;
    if (m->mem_pct  >= c->mem_warn)  n++;
    if (m->disk_pct >= c->disk_warn) n++;
    for (int i = 0; i < c->nservices; i++)
        if (c->services[i].known && !c->services[i].up) n++;
    return n;
}

void print_report(FILE *o, const config_t *c, const metrics_t *m) {
    char ts[32];
    struct tm tmv;
    localtime_r(&m->ts, &tmv);
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);
    unsigned long long u = m->uptime_s;

    fprintf(o, "Time      : %s\n", ts);
    fprintf(o, "Uptime    : %llud %lluh %llum\n", u / 86400, (u % 86400) / 3600, (u % 3600) / 60);
    fprintf(o, "CPU       : %5.1f%%%s\n", m->cpu_pct,  m->cpu_pct  >= c->cpu_warn  ? "  [WARN]" : "");
    fprintf(o, "Memory    : %5.1f%%%s\n", m->mem_pct,  m->mem_pct  >= c->mem_warn  ? "  [WARN]" : "");
    fprintf(o, "Disk (%s): %5.1f%%%s\n", c->disk_path, m->disk_pct, m->disk_pct >= c->disk_warn ? "  [WARN]" : "");
    fprintf(o, "Load avg  : %.2f %.2f %.2f\n", m->load1, m->load5, m->load15);
    fprintf(o, "Services  :%s\n", c->nservices ? "" : " none configured");
    for (int i = 0; i < c->nservices; i++) {
        const service_t *s = &c->services[i];
        const char *st = !s->known ? "UNKNOWN" : s->up ? "UP" : "DOWN";
        fprintf(o, "  %-14s %s:%-5d %-8s", s->name, s->host, s->port, st);
        if (s->known && s->up) fprintf(o, "%.1f ms", s->latency_ms);
        fputc('\n', o);
    }
}

pid_t daemon_pid(void) {
    char p[512];
    cres_path(p, sizeof p, "crescosd.pid");
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    int pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    if (pid > 0 && (kill(pid, 0) == 0 || errno == EPERM)) return pid;
    return 0;
}
