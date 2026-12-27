/*
 * Overtone control thread.
 *
 * Reads OT_DIR/state.conf (key=value lines, written by the CLI/WebUI with
 * write-temp-then-rename), publishes the parameters to audio threads through
 * a seqlock, and writes OT_DIR/status when a frontend touches OT_DIR/ping
 * or the set of instances changes.
 *
 * The audio HAL's SELinux domain (hal_audio_default) may read, create,
 * rename and inotify-watch files in /data/vendor/audio, so no policy patch
 * is needed.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <android/log.h>

#include "overtone.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, OT_LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, OT_LOG_TAG, __VA_ARGS__)

#define STATE_FILE OT_DIR "/state.conf"
#define STATUS_FILE OT_DIR "/status"
#define STATUS_TMP OT_DIR "/.status.tmp"

/* ---- parameter seqlock (single writer: the control thread) ---- */

static _Atomic uint32_t g_seq = 2; /* even = stable; starts "changed" vs instances' 0 */
static ot_params g_params = {.enabled = 1, .gain_db = 0.0f};

static void params_publish(const ot_params *p) {
    uint32_t s = atomic_load_explicit(&g_seq, memory_order_relaxed);
    atomic_store_explicit(&g_seq, s + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    g_params = *p;
    atomic_store_explicit(&g_seq, s + 2, memory_order_release);
}

int ot_params_fetch(uint32_t *seen_seq, ot_params *out) {
    uint32_t s1 = atomic_load_explicit(&g_seq, memory_order_acquire);
    if (s1 == *seen_seq || (s1 & 1u)) return 0;
    ot_params tmp = g_params;
    atomic_thread_fence(memory_order_acquire);
    uint32_t s2 = atomic_load_explicit(&g_seq, memory_order_relaxed);
    if (s1 != s2) return 0; /* writer raced us; pick it up next block */
    *out = tmp;
    *seen_seq = s1;
    return 1;
}

/* ---- instance registry (binder threads + control thread; never the audio thread) ---- */

static void control_wake(void);

static pthread_mutex_t g_reg_lock = PTHREAD_MUTEX_INITIALIZER;
static ot_effect *g_reg[OT_MAX_INSTANCES];

void ot_registry_add(ot_effect *e) {
    pthread_mutex_lock(&g_reg_lock);
    for (int i = 0; i < OT_MAX_INSTANCES; i++) {
        if (g_reg[i] == NULL) {
            g_reg[i] = e;
            break;
        }
    }
    pthread_mutex_unlock(&g_reg_lock);
    control_wake();
}

void ot_registry_remove(ot_effect *e) {
    pthread_mutex_lock(&g_reg_lock);
    for (int i = 0; i < OT_MAX_INSTANCES; i++) {
        if (g_reg[i] == e) g_reg[i] = NULL;
    }
    pthread_mutex_unlock(&g_reg_lock);
    control_wake();
}

/* ---- config parsing ---- */

static char g_cfg_error[128];
static uint32_t g_cfg_loads;
static struct timespec g_cfg_mtime;

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) *--end = '\0';
    return s;
}

static int parse_config(char *text, ot_params *p) {
    ot_params n = {.enabled = 1, .gain_db = 0.0f};
    int lineno = 0;
    for (char *save = NULL, *line = strtok_r(text, "\n", &save); line != NULL;
         line = strtok_r(NULL, "\n", &save)) {
        lineno++;
        line = trim(line);
        if (*line == '\0' || *line == '#') continue;
        char *eq = strchr(line, '=');
        if (eq == NULL) {
            snprintf(g_cfg_error, sizeof(g_cfg_error), "line %d: missing '='", lineno);
            return -1;
        }
        *eq = '\0';
        char *key = trim(line), *val = trim(eq + 1);
        char *endp = NULL;
        if (strcmp(key, "enabled") == 0) {
            n.enabled = strtol(val, &endp, 10) != 0;
        } else if (strcmp(key, "gain_db") == 0) {
            n.gain_db = clampf(strtof(val, &endp), -24.0f, 6.0f);
        } else {
            continue; /* unknown keys are ignored so newer frontends don't break older engines */
        }
        if (endp == val) {
            snprintf(g_cfg_error, sizeof(g_cfg_error), "line %d: bad value for %s", lineno, key);
            return -1;
        }
    }
    *p = n;
    return 0;
}

static void load_config(int force) {
    struct stat st;
    if (stat(STATE_FILE, &st) != 0) {
        if (errno != ENOENT) snprintf(g_cfg_error, sizeof(g_cfg_error), "stat: %s", strerror(errno));
        return;
    }
    if (!force && st.st_mtim.tv_sec == g_cfg_mtime.tv_sec &&
        st.st_mtim.tv_nsec == g_cfg_mtime.tv_nsec)
        return;
    g_cfg_mtime = st.st_mtim;

    static char buf[16384];
    int fd = open(STATE_FILE, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(g_cfg_error, sizeof(g_cfg_error), "open: %s", strerror(errno));
        LOGW("config open failed: %s", strerror(errno));
        return;
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n < 0) {
        snprintf(g_cfg_error, sizeof(g_cfg_error), "read: %s", strerror(errno));
        return;
    }
    buf[n] = '\0';

    ot_params p;
    if (parse_config(buf, &p) != 0) {
        LOGW("config rejected: %s", g_cfg_error);
        return;
    }
    g_cfg_error[0] = '\0';
    g_cfg_loads++;
    params_publish(&p);
    LOGI("config loaded (#%u): enabled=%d gain_db=%.1f", g_cfg_loads, p.enabled, p.gain_db);
}

/* ---- status ---- */

static float db(float lin) {
    return lin > 1e-9f ? 20.0f * log10f(lin) : -180.0f;
}

static float load_peak(_Atomic uint32_t *slot) {
    uint32_t u = atomic_load_explicit(slot, memory_order_relaxed);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static const char *fmt_name(uint32_t f) {
    switch (f) {
    case AUDIO_FORMAT_PCM_FLOAT: return "float";
    case AUDIO_FORMAT_PCM_16_BIT: return "s16";
    default: return "?";
    }
}

static int format_instance(char *out, size_t cap, ot_effect *e) {
    static const char *states[] = {"uninit", "ready", "active"};
    int st = atomic_load(&e->state);
    return snprintf(out, cap,
                    "session=%d io=%d state=%s rate=%u fmt=%s dev=0x%x vol=%.3f/%.3f "
                    "blocks=%u frames=%u peak_in_db=%.1f peak_out_db=%.1f peak_mix_db=%.1f layout=%u "
                    "clips=%u seq=%u",
                    e->session, e->io, (st >= 0 && st <= 2) ? states[st] : "?",
                    atomic_load(&e->rate), fmt_name(atomic_load(&e->format)),
                    atomic_load(&e->device), atomic_load(&e->vol_l) / 16777216.0,
                    atomic_load(&e->vol_r) / 16777216.0, atomic_load(&e->blocks),
                    atomic_load(&e->frames), db(load_peak(&e->peak_in)),
                    db(load_peak(&e->peak_out)), db(load_peak(&e->peak_mix)),
                    atomic_load(&e->layout), atomic_load(&e->clips),
                    atomic_load(&e->param_seq));
}

void ot_dump_instance(int fd, ot_effect *e) {
    char line[512];
    format_instance(line, sizeof(line), e);
    dprintf(fd, "Overtone %s: %s\n", OT_VERSION, line);
}

static struct timespec g_start;

static void write_status(void) {
    static char buf[8192];
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int len = snprintf(buf, sizeof(buf),
                       "engine=%s\npid=%d\nuptime_s=%ld\nconfig_loads=%u\nconfig_seq=%u\n"
                       "config_error=%s\nenabled=%d\ngain_db=%.1f\n",
                       OT_VERSION, (int)getpid(), (long)(now.tv_sec - g_start.tv_sec), g_cfg_loads,
                       atomic_load(&g_seq), g_cfg_error, g_params.enabled, g_params.gain_db);
    int count = 0;
    pthread_mutex_lock(&g_reg_lock);
    for (int i = 0; i < OT_MAX_INSTANCES && len < (int)sizeof(buf) - 600; i++) {
        if (g_reg[i] == NULL) continue;
        len += snprintf(buf + len, sizeof(buf) - len, "inst%d=", count++);
        len += format_instance(buf + len, sizeof(buf) - len, g_reg[i]);
        buf[len++] = '\n';
    }
    pthread_mutex_unlock(&g_reg_lock);
    len += snprintf(buf + len, sizeof(buf) - len, "instances=%d\n", count);

    int fd = open(STATUS_TMP, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    ssize_t w = write(fd, buf, (size_t)len);
    close(fd);
    if (w == len) rename(STATUS_TMP, STATUS_FILE);
}

/* ---- thread ----
 *
 * The thread sleeps in poll() with no timeout and wakes only when:
 *   - state.conf is replaced (reload),
 *   - a frontend touches OT_DIR/ping (write status),
 *   - an instance is created or released (eventfd from the registry; write status).
 * Its own status writes don't wake it: events for other names are drained and ignored.
 * If the directory doesn't exist yet it retries the watch every 5 s.
 */

static int g_wake_fd = -1; /* eventfd, signalled on registry changes */

static void control_wake(void) {
    if (g_wake_fd >= 0) {
        uint64_t one = 1;
        ssize_t r = write(g_wake_fd, &one, sizeof(one));
        (void)r;
    }
}

static void *control_main(void *arg) {
    (void)arg;
    /* Inherited nice is -16 (the HAL's binder/audio priority); file I/O belongs well below that. */
    setpriority(PRIO_PROCESS, 0, 10);
    clock_gettime(CLOCK_MONOTONIC, &g_start);
    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    int wd = -1;
    LOGI("control thread up (pid %d), dir %s", (int)getpid(), OT_DIR);
    load_config(1);
    for (;;) {
        if (wd < 0 && ifd >= 0) {
            wd = inotify_add_watch(ifd, OT_DIR,
                                   IN_CLOSE_WRITE | IN_MOVED_TO | IN_ATTRIB | IN_DELETE_SELF |
                                       IN_MOVE_SELF);
            if (wd >= 0) {
                LOGI("watching %s", OT_DIR);
                load_config(1);
                write_status();
            }
        }
        struct pollfd pfd[2] = {{.fd = ifd, .events = POLLIN}, {.fd = g_wake_fd, .events = POLLIN}};
        int r = poll(pfd, 2, wd >= 0 ? -1 : 5000);
        if (r < 0) {
            if (errno != EINTR) usleep(100000); /* never spin on an unexpected error */
            continue;
        }
        int reload = 0, status = 0;
        if (pfd[1].revents & POLLIN) {
            uint64_t v;
            ssize_t n = read(g_wake_fd, &v, sizeof(v));
            (void)n;
            status = 1;
        }
        if (pfd[0].revents & POLLIN) {
            char ev[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
            ssize_t n;
            while ((n = read(ifd, ev, sizeof(ev))) > 0) {
                for (char *p = ev; p < ev + n;) {
                    struct inotify_event *ie = (struct inotify_event *)p;
                    if (ie->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) wd = -1;
                    if (ie->len && strcmp(ie->name, "state.conf") == 0 &&
                        (ie->mask & (IN_CLOSE_WRITE | IN_MOVED_TO)))
                        reload = 1;
                    if (ie->len && strcmp(ie->name, "ping") == 0) status = 1;
                    p += sizeof(struct inotify_event) + ie->len;
                }
            }
        }
        if (wd < 0) load_config(0); /* mtime fallback while the watch is unavailable */
        if (reload) load_config(1);
        if (reload || status) write_status();
    }
    return NULL;
}

static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void start_once(void) {
    g_wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
#if __ANDROID_API__ >= 28
    /* Binder threads calling create_effect may carry inherited RT priority;
     * the control thread does file I/O and must not run at RT priority. */
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_OTHER);
    struct sched_param sp = {.sched_priority = 0};
    pthread_attr_setschedparam(&a, &sp);
#endif
    pthread_t t;
    if (pthread_create(&t, &a, control_main, NULL) == 0) {
        pthread_setname_np(t, "overtone-ctl");
    } else {
        LOGW("control thread start failed");
    }
    pthread_attr_destroy(&a);
}

void ot_control_start(void) {
    pthread_once(&g_once, start_once);
}
