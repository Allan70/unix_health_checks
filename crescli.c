/* crescli - CresOS health check command line tool */
#define _GNU_SOURCE
#include "health.h"

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static void usage(void) {
    puts("Cres Dynamics Security CLI\n"
         "\n"
         "Usage: crescli <command>\n"
         "\n"
         "  install                       create state dir and default config\n"
         "  start | stop | restart        control the daemon\n"
         "  reload                        make the daemon re-read its config\n"
         "  status                        daemon state + latest snapshot\n"
         "  check                         run all checks now (exit 1 if unhealthy)\n"
         "  logs [-n N]                   show last N log lines (default 20)\n"
         "  add-service <name> <host> <port>   watch a new TCP service\n"
         "\n"
         "State dir: $CRESOS_DIR, else /var/health_check (root) or ~/.local/state/crescos");
}

static void conf_path(char *out, size_t n) { cres_path(out, n, "crescos.conf"); }

static int load_config(config_t *c) {
    char p[512];
    config_defaults(c);
    conf_path(p, sizeof p);
    if (config_load(c, p) != 0) {
        fprintf(stderr, "(no config at %s, using defaults; run 'crescli install')\n", p);
        return -1;
    }
    return 0;
}

static int cmd_install(void) {
    if (mkdir_p(cres_dir(), 0750) != 0) {
        fprintf(stderr, "Cannot create %s: %s\n", cres_dir(), strerror(errno));
        return 1;
    }
    char p[512];
    conf_path(p, sizeof p);
    if (file_exists(p)) {
        printf("Config already exists: %s\n", p);
    } else if (config_write_default(p) == 0) {
        printf("Created %s\n", p);
    } else {
        perror("write config");
        return 1;
    }
    printf("State directory: %s\nNext: crescli start\n", cres_dir());
    return 0;
}

static int cmd_check(void) {
    config_t c;
    load_config(&c);

    cpu_stat_t prev;
    cpu_sample(&prev);
    for (int i = 0; i < c.nservices; i++) service_probe(&c.services[i]);
    usleep(500000);                               /* CPU % needs two samples */

    metrics_t m;
    collect_metrics(&m, &prev, &c);
    print_report(stdout, &c, &m);

    int problems = count_problems(&c, &m);
    printf("\n%s\n", problems ? "UNHEALTHY" : "HEALTHY");
    return problems ? 1 : 0;
}

static int cmd_status(void) {
    pid_t p = daemon_pid();
    if (p) printf("Daemon    : running (pid %d)\n", p);
    else   printf("Daemon    : stopped\n");

    char path[512];
    cres_path(path, sizeof path, "status.txt");
    FILE *f = fopen(path, "r");
    if (!f) { puts("No snapshot yet."); return p ? 0 : 3; }
    char line[512];
    while (fgets(line, sizeof line, f)) fputs(line, stdout);
    fclose(f);
    return p ? 0 : 3;
}

static int cmd_logs(int n) {
    char path[512];
    cres_path(path, sizeof path, "crescos.log");
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "No log file at %s\n", path); return 1; }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return 1; }
    size_t r = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[r] = 0;

    char *p = buf + r;
    if (r > 0 && p[-1] == '\n') p--;
    int lines = 0;
    while (p > buf) {
        p--;
        if (*p == '\n' && ++lines == n) { p++; break; }
    }
    fputs(p, stdout);
    free(buf);
    return 0;
}

static int cmd_start(void) {
    pid_t p = daemon_pid();
    if (p) { printf("Already running (pid %d)\n", p); return 0; }

    pid_t c = fork();
    if (c < 0) { perror("fork"); return 1; }
    if (c == 0) {
        execlp("crescosd", "crescosd", (char *)NULL);
        execl("./crescosd", "crescosd", (char *)NULL);
        perror("cannot exec crescosd");
        _exit(127);
    }
    int st;
    waitpid(c, &st, 0);
    usleep(300000);
    p = daemon_pid();
    if (p) { printf("Started (pid %d)\n", p); return 0; }
    fprintf(stderr, "Failed to start. Check: crescli logs\n");
    return 1;
}

static int cmd_stop(void) {
    pid_t p = daemon_pid();
    if (!p) { puts("Not running"); return 0; }
    if (kill(p, SIGTERM) != 0) { perror("kill"); return 1; }
    for (int i = 0; i < 50; i++) {
        if (!daemon_pid()) { puts("Stopped"); return 0; }
        usleep(100000);
    }
    fprintf(stderr, "Daemon did not exit within 5s (pid %d)\n", p);
    return 1;
}

static int cmd_reload(void) {
    pid_t p = daemon_pid();
    if (!p) { puts("Not running"); return 1; }
    if (kill(p, SIGHUP) != 0) { perror("kill"); return 1; }
    puts("Reload signalled");
    return 0;
}

static bool valid_token(const char *s) {
    if (!*s) return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("-_.:", *s)) return false;
    return true;
}

static int cmd_add_service(const char *name, const char *host, const char *port_s) {
    int port = atoi(port_s);
    if (!valid_token(name) || !valid_token(host) || port < 1 || port > 65535) {
        fprintf(stderr, "Invalid arguments (names/hosts: letters, digits, - _ . :)\n");
        return 1;
    }
    char p[512];
    conf_path(p, sizeof p);
    if (!file_exists(p) && cmd_install() != 0) return 1;

    FILE *f = fopen(p, "a");
    if (!f) { perror("open config"); return 1; }
    fprintf(f, "service=%s %s %d\n", name, host, port);
    fclose(f);
    printf("Added %s (%s:%d)\n", name, host, port);
    if (daemon_pid()) cmd_reload();
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 1; }
    cres_dir_init();
    const char *cmd = argv[1];

    if (!strcmp(cmd, "install"))  return cmd_install();
    if (!strcmp(cmd, "check"))    return cmd_check();
    if (!strcmp(cmd, "status"))   return cmd_status();
    if (!strcmp(cmd, "start"))    return cmd_start();
    if (!strcmp(cmd, "stop"))     return cmd_stop();
    if (!strcmp(cmd, "reload"))   return cmd_reload();
    if (!strcmp(cmd, "restart")) { cmd_stop(); return cmd_start(); }
    if (!strcmp(cmd, "logs")) {
        int n = 20;
        if (argc >= 4 && !strcmp(argv[2], "-n")) n = atoi(argv[3]);
        return cmd_logs(n > 0 ? n : 20);
    }
    if (!strcmp(cmd, "add-service")) {
        if (argc != 5) { usage(); return 1; }
        return cmd_add_service(argv[2], argv[3], argv[4]);
    }
    usage();
    return !(!strcmp(cmd, "-h") || !strcmp(cmd, "--help") || !strcmp(cmd, "help"));
}
