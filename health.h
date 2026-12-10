#ifndef HEALTH_H
#define HEALTH_H

#include <stdbool.h>
#include <stdio.h>
#include <stddef.h>
#include <sys/types.h>
#include <time.h>

#define MAX_SERVICES 32
#define NAME_LEN 64

typedef struct {
    char   name[NAME_LEN];
    char   host[128];
    int    port;
    bool   up;          /* result of last probe */
    bool   known;       /* probed at least once */
    int    fails;       /* consecutive failures */
    double latency_ms;
} service_t;

typedef struct {
    int    interval;        /* seconds between checks */
    int    fail_threshold;  /* consecutive failures before a service is DOWN */
    double cpu_warn, mem_warn, disk_warn;
    char   disk_path[256];
    char   alert_cmd[512];  /* run via sh -c, message in $CRESOS_ALERT */
    int    nservices;
    service_t services[MAX_SERVICES];
} config_t;

typedef struct {
    time_t ts;
    double cpu_pct, mem_pct, disk_pct;
    double load1, load5, load15;
    unsigned long long uptime_s;
} metrics_t;

typedef struct { unsigned long long idle, total; } cpu_stat_t;

/* paths */
void        cres_dir_init(void);
const char *cres_dir(void);
void        cres_path(char *out, size_t n, const char *file);
int         mkdir_p(const char *path, mode_t mode);
bool        directory_exists(const char *path);
bool        file_exists(const char *path);

/* config */
void config_defaults(config_t *c);
int  config_load(config_t *c, const char *path);
int  config_write_default(const char *path);

/* metrics and probes */
int  cpu_sample(cpu_stat_t *s);
void collect_metrics(metrics_t *m, cpu_stat_t *prev, const config_t *c);
bool check_tcp(const char *host, int port, int timeout_ms, double *latency_ms);
bool service_probe(service_t *s);

/* reporting */
int   count_problems(const config_t *c, const metrics_t *m);
void  print_report(FILE *o, const config_t *c, const metrics_t *m);
pid_t daemon_pid(void);

#endif
