/* Nema Panel - utilities: logging, files, event loop, timers, processes */
#include "nema.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ------------------------------------------------------------ logging */

static FILE *g_log;
static bool  g_verbose;
static int   g_logcount;
static char  g_logpath[512];

bool mkdir_p(const char *path, int mode)
{
    char tmp[512];
    str_copy(tmp, sizeof tmp, path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, mode) < 0 && errno != EEXIST) return false;
            *p = '/';
        }
    }
    if (mkdir(tmp, mode) < 0 && errno != EEXIST) return false;
    return true;
}

void log_init(bool verbose)
{
    g_verbose = verbose;
    char dir[400];
    const char *st = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    if (st && *st) snprintf(dir, sizeof dir, "%s/nema", st);
    else snprintf(dir, sizeof dir, "%s/.local/state/nema", home ? home : "/tmp");
    mkdir_p(dir, 0700);
    snprintf(g_logpath, sizeof g_logpath, "%s/panel.log", dir);
    g_log = fopen(g_logpath, "a");
    if (g_log) setvbuf(g_log, NULL, _IOLBF, 0);
}

static void log_rotate(void)
{
    if (!g_log) return;
    long sz = ftell(g_log);
    if (sz < 512 * 1024) return;
    fclose(g_log);
    char old[560];
    snprintf(old, sizeof old, "%s.1", g_logpath);
    rename(g_logpath, old);
    g_log = fopen(g_logpath, "a");
    if (g_log) setvbuf(g_log, NULL, _IOLBF, 0);
}

void nlog(int lvl, const char *fmt, ...)
{
    if (lvl > 2 && !g_verbose) return;
    static const char *names[] = { "ERROR", "WARN", "INFO", "DEBUG" };
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    char ts[32];
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
    if (g_log) {
        fprintf(g_log, "%s [%d] %s: %s\n", ts, (int)getpid(), names[lvl], msg);
        if (++g_logcount % 64 == 0) log_rotate();
    }
    if (g_verbose || lvl == 0) fprintf(stderr, "nema-panel: %s: %s\n", names[lvl], msg);
}

/* ---------------------------------------------------- strings / files */

void str_copy(char *dst, size_t n, const char *src)
{
    if (n == 0) return;
    if (!src) { dst[0] = 0; return; }
    size_t len = strlen(src);
    if (len >= n) {
        len = n - 1;
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;
    }
    memmove(dst, src, len);
    dst[len] = 0;
}

void str_trim(char *s)
{
    char *a = s;
    while (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n') a++;
    size_t n = strlen(a);
    while (n > 0 && (a[n - 1] == ' ' || a[n - 1] == '\t' || a[n - 1] == '\r' || a[n - 1] == '\n')) n--;
    memmove(s, a, n);
    s[n] = 0;
}

bool file_write_atomic(const char *path, const char *data, size_t len)
{
    char tmp[560];
    snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) { LOGE("cannot write %s: %s", tmp, strerror(errno)); return false; }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            LOGE("write failed for %s: %s", tmp, strerror(errno));
            close(fd);
            unlink(tmp);
            return false;
        }
        off += (size_t)w;
    }
    fsync(fd);
    close(fd);
    if (rename(tmp, path) < 0) {
        LOGE("rename %s -> %s failed: %s", tmp, path, strerror(errno));
        unlink(tmp);
        return false;
    }
    return true;
}

char *file_read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = NULL;
    size_t cap = 0, n = 0;
    for (;;) {
        if (n + 4097 > cap) {
            cap = cap ? cap * 2 : 8192;
            if (cap > 1u << 20) { free(buf); fclose(f); return NULL; }
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); fclose(f); return NULL; }
            buf = nb;
        }
        size_t r = fread(buf + n, 1, 4096, f);
        n += r;
        if (r < 4096) break;
    }
    fclose(f);
    if (!buf) return NULL;
    buf[n] = 0;
    if (len) *len = n;
    return buf;
}

const char *config_dir(void)
{
    static char dir[400];
    if (dir[0]) return dir;
    const char *x = getenv("XDG_CONFIG_HOME");
    const char *h = getenv("HOME");
    if (x && *x) snprintf(dir, sizeof dir, "%s/nema", x);
    else snprintf(dir, sizeof dir, "%s/.config/nema", h ? h : "/tmp");
    return dir;
}

/* ------------------------------------------------------- event loop */

#define MAX_FDS 64
#define MAX_TIMERS 48

typedef struct { int fd; short ev; FdCb cb; void *ud; } FdEnt;
typedef struct { int id; int64_t due; TimerCb cb; void *ud; } TimerEnt;

static FdEnt fds[MAX_FDS];
static int   nfds;
static TimerEnt timers[MAX_TIMERS];
static int   next_tid = 1;
static void (*pre_poll)(void);
volatile bool ev_quit;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool ev_add(int fd, short events, FdCb cb, void *ud)
{
    if (fd < 0 || nfds >= MAX_FDS) return false;
    fds[nfds++] = (FdEnt){ fd, events, cb, ud };
    return true;
}

void ev_del(int fd)
{
    for (int i = 0; i < nfds; i++)
        if (fds[i].fd == fd) fds[i].fd = -1;
}

int timer_add(unsigned ms, TimerCb cb, void *ud)
{
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].id == 0) {
            timers[i].id = next_tid++;
            if (next_tid <= 0) next_tid = 1;
            timers[i].due = now_ms() + (int64_t)ms;
            timers[i].cb = cb;
            timers[i].ud = ud;
            return timers[i].id;
        }
    }
    LOGW("timer table full");
    return 0;
}

void timer_cancel(int id)
{
    if (id <= 0) return;
    for (int i = 0; i < MAX_TIMERS; i++)
        if (timers[i].id == id) timers[i].id = 0;
}

void ev_set_pre_poll(void (*fn)(void)) { pre_poll = fn; }

void ev_step(void)
{
    /* compact deleted entries */
    int j = 0;
    for (int i = 0; i < nfds; i++)
        if (fds[i].fd >= 0) fds[j++] = fds[i];
    nfds = j;

    if (pre_poll) pre_poll();

    int64_t now = now_ms();
    int timeout = 30000;
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].id) {
            int64_t d = timers[i].due - now;
            if (d < 0) d = 0;
            if (d < timeout) timeout = (int)d;
        }
    }

    struct pollfd pfd[MAX_FDS];
    int n = nfds;
    for (int i = 0; i < n; i++) {
        pfd[i].fd = fds[i].fd;
        pfd[i].events = fds[i].ev;
        pfd[i].revents = 0;
    }
    int r = poll(pfd, (nfds_t)n, timeout);
    if (r < 0 && errno != EINTR) {
        LOGE("poll: %s", strerror(errno));
        usleep(50000);
    }
    if (r > 0) {
        for (int i = 0; i < n; i++) {
            if (pfd[i].revents && fds[i].fd == pfd[i].fd && fds[i].fd >= 0)
                fds[i].cb(fds[i].fd, pfd[i].revents, fds[i].ud);
        }
    }

    now = now_ms();
    for (int i = 0; i < MAX_TIMERS; i++) {
        if (timers[i].id && timers[i].due <= now) {
            TimerCb cb = timers[i].cb;
            void *ud = timers[i].ud;
            timers[i].id = 0;
            cb(ud);
        }
    }
}

/* -------------------------------------------------------- processes */

bool cmd_exists(const char *cmd)
{
    if (!cmd) return false;
    while (*cmd == ' ') cmd++;
    char tok[256];
    size_t n = 0;
    while (cmd[n] && cmd[n] != ' ' && n < sizeof tok - 1) { tok[n] = cmd[n]; n++; }
    tok[n] = 0;
    if (!n) return false;
    if (strchr(tok, '/')) return access(tok, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path) path = "/usr/local/bin:/usr/bin:/bin";
    char *dup = strdup(path);
    if (!dup) return false;
    bool found = false;
    char *save = NULL;
    for (char *d = strtok_r(dup, ":", &save); d && !found; d = strtok_r(NULL, ":", &save)) {
        char full[600];
        snprintf(full, sizeof full, "%s/%s", d, tok);
        if (access(full, X_OK) == 0) found = true;
    }
    free(dup);
    return found;
}

static void child_reset(void)
{
    sigset_t e;
    sigemptyset(&e);
    sigprocmask(SIG_SETMASK, &e, NULL);
    signal(SIGPIPE, SIG_DFL);
    signal(SIGCHLD, SIG_DFL);
    signal(SIGHUP, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
}

bool spawn_shell(const char *cmd)
{
    if (!cmd || !*cmd) return false;
    pid_t p = fork();
    if (p < 0) { LOGE("fork failed: %s", strerror(errno)); return false; }
    if (p == 0) {
        pid_t q = fork();
        if (q != 0) _exit(q < 0 ? 1 : 0);
        setsid();
        child_reset();
        for (int fd = 3; fd < 256; fd++) close(fd);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int st;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
    LOGI("spawned: %s", cmd);
    return true;
}

void reap_children(void)
{
    while (waitpid(-1, NULL, WNOHANG) > 0) {}
}

typedef struct {
    bool   used;
    pid_t  pid;
    int    fd, tid;
    char   buf[8192];
    size_t len;
    RunCb  cb;
    void  *ud;
} Run;
static Run runs[8];

static void run_finish(Run *r)
{
    ev_del(r->fd);
    close(r->fd);
    timer_cancel(r->tid);
    r->buf[r->len] = 0;
    RunCb cb = r->cb;
    void *ud = r->ud;
    char out[sizeof r->buf];
    memcpy(out, r->buf, r->len + 1);
    r->used = false;
    if (cb) cb(out, ud);
}

static void run_read(int fd, short rev, void *ud)
{
    (void)rev;
    Run *r = ud;
    for (;;) {
        ssize_t n = read(fd, r->buf + r->len, sizeof r->buf - 1 - r->len);
        if (n > 0) {
            r->len += (size_t)n;
            if (r->len >= sizeof r->buf - 1) { run_finish(r); return; }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return;
        run_finish(r);
        return;
    }
}

static void run_timeout(void *ud)
{
    Run *r = ud;
    LOGW("helper process %d timed out, killing", (int)r->pid);
    r->tid = 0;
    kill(r->pid, SIGKILL);
}

bool run_async(char *const argv[], RunCb cb, void *ud)
{
    Run *r = NULL;
    for (int i = 0; i < 8; i++) if (!runs[i].used) { r = &runs[i]; break; }
    if (!r) { LOGW("too many helper processes"); return false; }
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) return false;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return false; }
    if (p == 0) {
        child_reset();
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 2); }
        dup2(pfd[1], 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);
    memset(r, 0, sizeof *r);
    r->used = true;
    r->pid = p;
    r->fd = pfd[0];
    r->cb = cb;
    r->ud = ud;
    r->tid = timer_add(3000, run_timeout, r);
    if (!ev_add(r->fd, POLLIN, run_read, r)) {
        close(r->fd);
        timer_cancel(r->tid);
        r->used = false;
        kill(p, SIGKILL);
        return false;
    }
    return true;
}
