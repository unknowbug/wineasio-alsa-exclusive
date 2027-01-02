/*
 * WineASIO Unix side: direct ALSA hw backend (exclusive hardware access).
 *
 * No JACK server and no PipeWire audio graph in this path. The optional
 * pw-reserve helper only asks PipeWire/WirePlumber to release the card.
 * The ASIO device string passed
 * from the PE side is an ALSA PCM name such as "hw:CARD=X20,DEV=0".
 *
 * Playback is stereo Int32LSB on the ASIO side; the backend converts to the
 * hardware format (S32_LE, S24_3LE, S24_LE or S16_LE) selected from the
 * device's supported formats.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#ifndef WINE_UNIX_LIB
#define WINE_UNIX_LIB
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>
#include <limits.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <poll.h>
#include <alsa/asoundlib.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/unixlib.h"
#include "unixlib.h"

#define ERR(fmt, ...) do { fprintf(stderr, "wineasio:err: " fmt, ##__VA_ARGS__); } while (0)
#define WARN(fmt, ...) do { fprintf(stderr, "wineasio:warn: " fmt, ##__VA_ARGS__); } while (0)

#define MAX_OUTPUTS 2
#define MAX_RATES 32

typedef struct {
    BOOL active;
    void *pe_buffer[2];
    char name[32];
} OutChannel;

typedef struct {
    snd_pcm_t *pcm;
    char device[256];
    snd_pcm_format_t pcm_format;
    int pcm_channels;
    int bytes_per_sample;
    BOOL pcm_configured;
    BOOL is_bluealsa;
    BOOL bt_acquired;
    int bt_rate;
    int rt_priority;
    int audio_cpu;
    int callback_cpu;
    BOOL callback_affinity_set;
    int buffer_align;
    BOOL use_mmap;
    BOOL rate_rejected;
    char bt_mac[32];
    int sample_rate;
    int period_size;
    int buffer_size;
    int periods;

    int num_inputs;
    int num_outputs;
    OutChannel outputs[MAX_OUTPUTS];

    /* Callback hand-off between the ALSA thread and the PE callback thread. */
    pthread_mutex_t callback_lock;
    volatile LONG buffer_switch_pending;
    volatile INT64 pending_cycle;
    volatile INT64 sample_position;
    volatile INT64 system_time;
    BOOL sample_rate_changed;
    double new_sample_rate;
    BOOL reset_request;
    BOOL latency_changed;
    int event_fd;
    UINT64 cycle_seq;
    volatile UINT32 done_seq;
    volatile LONG host_attached;
    LONG buffer_index;

    /* ALSA audio thread */
    pthread_t audio_thread;
    volatile LONG thread_stop;
    BOOL thread_started;
    unsigned char *alsa_buf;
    size_t alsa_buf_size;

    int state;
    int hw_rates[MAX_RATES];
    int hw_rate_count;
    pid_t reserve_pid;
    volatile LONG device_lost;
    volatile UINT32 xrun_count;
} AsioStream;

enum { Loaded = 0, Initialized, Prepared, Running };

static BOOL rate_list_contains(const int *rates, int count, int rate)
{
    int i;

    for (i = 0; i < count; i++)
        if (rates[i] == rate)
            return TRUE;
    return FALSE;
}

static BOOL device_is_bluealsa(const char *device)
{
    return device && strncmp(device, "bluealsa:", 9) == 0;
}

static BOOL parse_bluealsa_mac(const char *device, char *mac, size_t mac_len)
{
    const char *p, *end;
    size_t len, i;

    if (!device || !mac || mac_len < 18)
        return FALSE;
    p = strstr(device, "DEV=");
    if (!p)
        return FALSE;
    p += 4;
    end = p + strcspn(p, ",; ");
    len = (size_t)(end - p);
    if (len != 17)
        return FALSE;
    for (i = 0; i < 17; i++) {
        if (i % 3 == 2) {
            if (p[i] != ':')
                return FALSE;
        } else if (!isxdigit((unsigned char)p[i])) {
            return FALSE;
        }
    }
    memcpy(mac, p, 17);
    mac[17] = '\0';
    for (i = 0; i < 17; i++)
        mac[i] = (char)toupper((unsigned char)mac[i]);
    return TRUE;
}

static const char *btctl_path(void)
{
    static char path[PATH_MAX];
    const char *env = getenv("WINEASIO_BTCTL");
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    const char *fixed[] = {
        "/usr/local/lib/wineasio/wineasio-btctl",
        "/usr/lib/wineasio/wineasio-btctl",
        "/usr/local/lib/wineasio/scripts/wineasio-btctl",
        "/usr/lib/wineasio/scripts/wineasio-btctl",
    };
    size_t i;

    if (env && env[0] && access(env, X_OK) == 0)
        return env;
    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/wineasio/bin/wineasio-btctl", xdg);
    else if (home && home[0])
        snprintf(path, sizeof(path), "%s/.config/wineasio/bin/wineasio-btctl", home);
    else
        path[0] = '\0';
    if (path[0] && access(path, X_OK) == 0)
        return path;
    for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
        if (access(fixed[i], X_OK) == 0)
            return fixed[i];
    }
    return "wineasio-btctl";
}

static int btctl_run(const char *arg1, const char *arg2, const char *arg3)
{
    const char *path = btctl_path();
    pid_t pid;
    int status;
    char *argv[5];
    int n = 0;

    argv[n++] = (char *)"wineasio-btctl";
    if (arg1) argv[n++] = (char *)arg1;
    if (arg2) argv[n++] = (char *)arg2;
    if (arg3) argv[n++] = (char *)arg3;
    argv[n] = NULL;

    pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO)
                close(fd);
        }
        if (strchr(path, '/'))
            execv(path, argv);
        else
            execvp(path, argv);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return -1;
    return 0;
}

static const char *ctl_path(void)
{
    static char path[PATH_MAX];
    const char *env = getenv("WINEASIO_CTL");
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    const char *fixed[] = {
        "/usr/local/lib/wineasio/wineasio-ctl",
        "/usr/lib/wineasio/wineasio-ctl",
        "/usr/local/lib/wineasio/tools/wineasio-ctl",
        "/usr/lib/wineasio/tools/wineasio-ctl",
    };
    size_t i;

    if (env && env[0] && access(env, X_OK) == 0)
        return env;
    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/wineasio/bin/wineasio-ctl", xdg);
    else if (home && home[0])
        snprintf(path, sizeof(path), "%s/.config/wineasio/bin/wineasio-ctl", home);
    else
        path[0] = '\0';
    if (path[0] && access(path, X_OK) == 0)
        return path;
    for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
        if (access(fixed[i], X_OK) == 0)
            return fixed[i];
    }
    return "wineasio-ctl";
}

/* Apply the configured IRQ affinity and C-state limit when an ASIO stream
 * starts.  Detached child with stdio to /dev/null so Start stays fast; the
 * helper only uses sudo -n, failures are recorded in tuning.log. */
static void ctl_apply_tuning_async(void)
{
    const char *path = ctl_path();
    pid_t pid = fork();
    int fd;

    if (pid < 0)
        return;
    if (pid == 0) {
        pid_t grandchild = fork();
        if (grandchild != 0)
            _exit(0);
        setsid();
        fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, STDIN_FILENO);
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO)
                close(fd);
        }
        if (strchr(path, '/'))
            execl(path, path, "apply-tuning", (char *)NULL);
        else
            execlp(path, path, "apply-tuning", (char *)NULL);
        _exit(127);
    }
    waitpid(pid, NULL, 0);
}

static int settings_get_int(const char *key, int default_value)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX], line[256], *p, *end;
    FILE *f;
    int value = default_value;

    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/wineasio/settings.conf", xdg);
    else if (home && home[0])
        snprintf(path, sizeof(path), "%s/.config/wineasio/settings.conf", home);
    else
        return default_value;
    f = fopen(path, "r");
    if (!f)
        return default_value;
    while (fgets(line, sizeof(line), f)) {
        p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == '#' || *p == '\n' || *p == '\r')
            continue;
        if (strncmp(p, key, strlen(key)) != 0 || p[strlen(key)] != '=')
            continue;
        p += strlen(key) + 1;
        value = (int)strtol(p, &end, 10);
        if (end == p)
            value = default_value;
        break;
    }
    fclose(f);
    return value;
}

/* Last stream statistics for wineasio-ctl / the control panel.  Written at
 * Stop so users can see xrun counts without reading Foobar's stderr. */
static void write_stream_status(AsioStream *stream, UINT32 xruns)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    FILE *f;

    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/wineasio/stream-status.conf", xdg);
    else if (home && home[0])
        snprintf(path, sizeof(path), "%s/.config/wineasio/stream-status.conf", home);
    else
        return;
    f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "rate=%d\n"
               "format=%s\n"
               "period_size=%d\n"
               "periods=%d\n"
               "buffer_size=%d\n"
               "xruns=%u\n"
               "mode=%s\n"
               "device=%s\n",
            stream->sample_rate,
            snd_pcm_format_name(stream->pcm_format),
            stream->period_size, stream->periods, stream->buffer_size,
            xruns, stream->use_mmap ? "mmap" : "rw", stream->device);
    fclose(f);
}

static int bt_fixed_rate(void)
{
    const char *env = getenv("WINEASIO_BT_RATE");
    long rate = 44100;

    if (env && env[0]) {
        char *end = NULL;
        long parsed = strtol(env, &end, 10);
        if (end && *end == '\0' && parsed >= 8000 && parsed <= 192000)
            rate = parsed;
    } else {
        rate = settings_get_int("bt_rate", 44100);
    }
    if (rate < 8000 || rate > 192000)
        rate = 44100;
    return (int)rate;
}

static int btctl_acquire(AsioStream *stream)
{
    if (btctl_run("acquire", stream->bt_mac, NULL) < 0)
        return -1;
    stream->bt_rate = bt_fixed_rate();
    stream->sample_rate = stream->bt_rate;
    stream->bt_acquired = TRUE;
    return 0;
}

static void btctl_stop_grace(AsioStream *stream)
{
    char grace[32];
    const char *env = getenv("WINEASIO_BT_IDLE_MS");
    long ms = env && env[0] ? strtol(env, NULL, 10)
                            : settings_get_int("bt_idle_ms", 2000);

    if (ms < 0)
        ms = 0;
    snprintf(grace, sizeof(grace), "%ld", ms);
    btctl_run("stop", "--grace", grace);
}

static void btctl_release(AsioStream *stream)
{
    if (stream->bt_acquired) {
        btctl_run("release", NULL, NULL);
        stream->bt_acquired = FALSE;
    }
}

static INT64 get_system_time(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    return (INT64)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int card_index_from_device(const char *device)
{
    const char *p;
    char id[64];
    size_t len;

    if (!device)
        return -1;
    p = strstr(device, "CARD=");
    if (p) {
        p += 5;
        len = strcspn(p, ",:");
        if (!len || len >= sizeof(id))
            return -1;
        memcpy(id, p, len);
        id[len] = '\0';
        return snd_card_get_index(id);
    }
    if (strncmp(device, "hw:", 3) == 0) {
        char *end;
        long card = strtol(device + 3, &end, 10);
        if (end != device + 3)
            return (int)card;
    }
    return -1;
}

static pid_t start_device_reservation(int card)
{
    char name[32];
    pid_t pid;

    if (card < 0)
        return 0;
    snprintf(name, sizeof(name), "Audio%d", card);
    pid = fork();
    if (pid < 0)
        return 0;
    if (pid == 0) {
        int fd;

        prctl(PR_SET_PDEATHSIG, SIGTERM);
        fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO) close(fd);
        }
        execlp("pw-reserve", "pw-reserve", "-n", name, "-a", "WineASIO",
               "-p", "100", "-r", (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void stop_device_reservation(AsioStream *stream)
{
    if (stream->reserve_pid > 0) {
        kill(stream->reserve_pid, SIGTERM);
        waitpid(stream->reserve_pid, NULL, 0);
        stream->reserve_pid = 0;
    }
}

static BOOL read_state_default_sink(char *sink, size_t sink_len)
{
    const char *xdg_state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    FILE *f;
    char line[512];

    if (xdg_state && xdg_state[0])
        snprintf(path, sizeof(path), "%s/wireplumber/default-nodes", xdg_state);
    else if (home && home[0])
        snprintf(path, sizeof(path), "%s/.local/state/wireplumber/default-nodes", home);
    else
        return FALSE;

    f = fopen(path, "r");
    if (!f)
        return FALSE;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "default.configured.audio.sink=", 30) != 0)
            continue;
        snprintf(sink, sink_len, "%.*s", (int)(sink_len - 1), line + 30);
        sink[strcspn(sink, "\r\n")] = '\0';
        fclose(f);
        return sink[0] != '\0';
    }
    fclose(f);
    return FALSE;
}

/* Direct PipeWire metadata query for the current default sink (no
 * wireplumber state file and no pactl needed).  pw-metadata prints lines
 * such as: update: id:0 key:'default.audio.sink'
 * value:'{"name":"alsa_output...."}' type:'Spa:String:JSON' */
static BOOL read_pw_default_sink(char *sink, size_t sink_len)
{
    FILE *f;
    char line[1024];

    f = popen("LC_ALL=C timeout 5 pw-metadata -n default 2>/dev/null", "r");
    if (!f)
        return FALSE;
    while (fgets(line, sizeof(line), f)) {
        const char *key = strstr(line, "key:'default.audio.sink'");
        const char *p, *end;

        if (!key)
            key = strstr(line, "key:'default.configured.audio.sink'");
        if (!key)
            continue;
        p = strstr(key, "\"name\"");
        if (!p)
            continue;
        p = strchr(p, ':');
        if (!p || !(p = strchr(p, '"')))
            continue;
        p++;
        end = strchr(p, '"');
        if (!end)
            continue;
        snprintf(sink, sink_len, "%.*s", (int)(end - p), p);
        sink[strcspn(sink, "\r\n")] = '\0';
        pclose(f);
        return sink[0] != '\0';
    }
    pclose(f);
    return FALSE;
}

static BOOL read_sink_alsa_map(const char *sink, char *device, size_t device_len)
{
    const char *xdg_config = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[PATH_MAX];
    FILE *f;
    char line[512];

    if (xdg_config && xdg_config[0])
        snprintf(path, sizeof(path), "%s/wineasio/pipewire-sink-map.conf", xdg_config);
    else if (home && home[0])
        snprintf(path, sizeof(path), "%s/.config/wineasio/pipewire-sink-map.conf", home);
    else
        return FALSE;

    f = fopen(path, "r");
    if (!f)
        return FALSE;
    while (fgets(line, sizeof(line), f)) {
        char *sep = strchr(line, '|');
        if (!sep)
            continue;
        *sep = '\0';
        if (strcmp(line, sink) != 0)
            continue;
        snprintf(device, device_len, "%s", sep + 1);
        device[strcspn(device, "\r\n")] = '\0';
        fclose(f);
        return device[0] != '\0';
    }
    fclose(f);
    return FALSE;
}

static BOOL bluez_sink_to_pcm(const char *sink, char *device, size_t device_len)
{
    const char *p;
    char mac[18];
    size_t i;

    if (!sink || strncmp(sink, "bluez_output.", 13) != 0 ||
        device_len < 64)
        return FALSE;
    p = sink + 13;
    if (strlen(p) < 17)
        return FALSE;
    for (i = 0; i < 17; i++) {
        if (i % 3 == 2) {
            if (p[i] != '_' && p[i] != ':')
                return FALSE;
            mac[i] = ':';
        } else {
            if (!isxdigit((unsigned char)p[i]))
                return FALSE;
            mac[i] = p[i];
        }
    }
    mac[17] = '\0';
    snprintf(device, device_len, "bluealsa:DEV=%s,PROFILE=a2dp", mac);
    return TRUE;
}

/* Map the current PipeWire default sink to its ALSA card so the standard
 * WineASIO entry still follows the system default device, while remaining a
 * direct hw: stream. */
static void resolve_default_device(char *out, size_t out_size)
{
    FILE *f;
    char sink[256] = "";
    char mapped[256];
    char line[512];
    int card = -1;
    BOOL in_sink = FALSE;

    snprintf(out, out_size, "default");
    if (!read_pw_default_sink(sink, sizeof(sink))) {
        f = popen("LC_ALL=C pactl get-default-sink 2>/dev/null", "r");
        if (f) {
            if (fgets(sink, sizeof(sink), f)) {
                pclose(f);
                sink[strcspn(sink, "\r\n")] = '\0';
            } else {
                pclose(f);
                sink[0] = '\0';
            }
        }
    }
    if (!sink[0]) {
        /* The configured state can be stale while BlueALSA temporarily owns
         * the A2DP transport; use it only when the runtime query is empty. */
        if (read_state_default_sink(sink, sizeof(sink))) {
            if (read_sink_alsa_map(sink, mapped, sizeof(mapped))) {
                snprintf(out, out_size, "%s", mapped);
                return;
            }
            if (bluez_sink_to_pcm(sink, out, out_size))
                return;
        }
    }
    if (sink[0]) {
        if (read_sink_alsa_map(sink, mapped, sizeof(mapped))) {
            snprintf(out, out_size, "%s", mapped);
            return;
        }
        if (bluez_sink_to_pcm(sink, out, out_size))
            return;
    } else {
        return;
    }

    f = popen("LC_ALL=C pactl list sinks 2>/dev/null", "r");
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "Name: ")) {
            in_sink = (strstr(line, sink) != NULL);
            continue;
        }
        if (strncmp(line, "Sink #", 6) == 0 || strncmp(line, "Source #", 8) == 0) {
            in_sink = FALSE;
            continue;
        }
        if (!in_sink)
            continue;
        if (strstr(line, "alsa.card = \"")) {
            const char *p = strstr(line, "alsa.card = \"") + strlen("alsa.card = \"");
            card = atoi(p);
            break;
        }
    }
    pclose(f);
    if (card >= 0)
        snprintf(out, out_size, "hw:%d,0", card);
}

static void wake_rt_thread(AsioStream *stream)
{
    syscall(SYS_futex, &stream->done_seq, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

static BOOL wait_for_host(AsioStream *stream, UINT32 seq, int nframes)
{
    struct timespec now, ts;
    INT64 timeout, start, left;
    UINT32 done;

    timeout = stream->sample_rate > 0 ? (INT64)(2e9 * nframes / stream->sample_rate) : 0;
    if (timeout < 5000000)
        timeout = 5000000;
    clock_gettime(CLOCK_MONOTONIC, &now);
    start = (INT64)now.tv_sec * 1000000000LL + now.tv_nsec;

    for (;;) {
        done = __atomic_load_n(&stream->done_seq, __ATOMIC_ACQUIRE);
        if ((INT32)(done - seq) >= 0)
            return TRUE;
        if (!__atomic_load_n(&stream->host_attached, __ATOMIC_ACQUIRE))
            return FALSE;
        clock_gettime(CLOCK_MONOTONIC, &now);
        left = start + timeout - ((INT64)now.tv_sec * 1000000000LL + now.tv_nsec);
        if (left <= 0)
            return FALSE;
        ts.tv_sec = left / 1000000000LL;
        ts.tv_nsec = left % 1000000000LL;
        syscall(SYS_futex, &stream->done_seq, FUTEX_WAIT_PRIVATE, done, &ts, NULL, 0);
    }
}

static void signal_cycle(AsioStream *stream, UINT32 seq)
{
    uint64_t val = 1;

    __atomic_store_n(&stream->pending_cycle, ((INT64)seq << 1) | stream->buffer_index,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&stream->buffer_switch_pending, TRUE, __ATOMIC_RELEASE);
    eventfd_write(stream->event_fd, val);
}

static void write_silence(AsioStream *stream, int periods)
{
    int i;

    if (!stream->alsa_buf || stream->period_size <= 0)
        return;
    memset(stream->alsa_buf, 0, stream->alsa_buf_size);
    for (i = 0; i < periods; i++) {
        snd_pcm_sframes_t n = snd_pcm_writei(stream->pcm, stream->alsa_buf,
                                             stream->period_size);
        if (n < 0) {
            if (n == -EPIPE) {
                snd_pcm_prepare(stream->pcm);
                continue;
            }
            break;
        }
    }
}

/* The interleaved period buffer sits on the audio thread's hot path; keep it
 * on 64-byte boundaries so a period never straddles cache lines and libc's
 * allocation header cannot shift it.  Size is rounded up to a full line. */
static void *alloc_alsa_buf(size_t size, int align)
{
    void *buf = NULL;

    if (align < 64) {
        if (size == 0)
            return NULL;
        return calloc(1, size);
    }
    size = (size + 63u) & ~(size_t)63u;
    if (size == 0)
        return NULL;
    if (posix_memalign(&buf, 64, size) != 0)
        return NULL;
    memset(buf, 0, size);
    return buf;
}

static void convert_output_range(AsioStream *stream, int index, int src_offset,
                                 unsigned char *dst, int frames)
{
    int i, ch;
    int32_t *left = (int32_t *)stream->outputs[0].pe_buffer[index];
    int32_t *right = (int32_t *)stream->outputs[1].pe_buffer[index];
    int have_left = stream->outputs[0].active && left;
    int have_right = stream->outputs[1].active && right;
    int32_t *mono = (!have_right && have_left) ? left : NULL;

    if (have_left)
        left += src_offset;
    if (have_right)
        right += src_offset;
    if (mono)
        mono += src_offset;

    if (stream->pcm_format == SND_PCM_FORMAT_S32_LE) {
        int32_t *out = (int32_t *)dst;
        for (i = 0; i < frames; i++) {
            for (ch = 0; ch < stream->pcm_channels; ch++) {
                int32_t v = 0;
                if (ch == 0 && have_left) v = left[i];
                else if (ch == 1 && have_right) v = right[i];
                else if (ch <= 1 && mono) v = mono[i];
                *out++ = v;
            }
        }
    } else if (stream->pcm_format == SND_PCM_FORMAT_S24_3LE) {
        unsigned char *out = dst;
        for (i = 0; i < frames; i++) {
            for (ch = 0; ch < stream->pcm_channels; ch++) {
                int32_t v = 0;
                uint32_t u;
                if (ch == 0 && have_left) v = left[i];
                else if (ch == 1 && have_right) v = right[i];
                else if (ch <= 1 && mono) v = mono[i];
                u = (uint32_t)v >> 8;
                *out++ = (unsigned char)(u & 0xff);
                *out++ = (unsigned char)((u >> 8) & 0xff);
                *out++ = (unsigned char)((u >> 16) & 0xff);
            }
        }
    } else if (stream->pcm_format == SND_PCM_FORMAT_S24_LE) {
        uint32_t *out = (uint32_t *)dst;
        for (i = 0; i < frames; i++) {
            for (ch = 0; ch < stream->pcm_channels; ch++) {
                int32_t v = 0;
                if (ch == 0 && have_left) v = left[i];
                else if (ch == 1 && have_right) v = right[i];
                else if (ch <= 1 && mono) v = mono[i];
                *out++ = ((uint32_t)v >> 8) & 0x00ffffff;
            }
        }
    } else {
        int16_t *out = (int16_t *)dst;
        for (i = 0; i < frames; i++) {
            for (ch = 0; ch < stream->pcm_channels; ch++) {
                int32_t v = 0;
                if (ch == 0 && have_left) v = left[i];
                else if (ch == 1 && have_right) v = right[i];
                else if (ch <= 1 && mono) v = mono[i];
                *out++ = (int16_t)(v >> 16);
            }
        }
    }
}

static void convert_output(AsioStream *stream, int index)
{
    convert_output_range(stream, index, 0, stream->alsa_buf, stream->period_size);
}

/* Start an mmap playback stream once enough frames have been committed to
 * reach the configured start threshold (the RW path does this inside
 * snd_pcm_writei). */
static void mmap_maybe_start(AsioStream *stream)
{
    snd_pcm_sframes_t avail, threshold;

    if (snd_pcm_state(stream->pcm) != SND_PCM_STATE_PREPARED)
        return;
    threshold = stream->buffer_size > stream->period_size ? stream->period_size : 0;
    avail = snd_pcm_avail_update(stream->pcm);
    if (avail >= 0 && avail <= threshold)
        snd_pcm_start(stream->pcm);
}

/* Write one period through the ALSA mmap ring: the converted samples go
 * straight into the driver's mapped buffer via snd_pcm_mmap_begin/commit. */
static void write_period_mmap(AsioStream *stream, int buffer_index, BOOL have_host)
{
    int done = 0;
    int total = stream->period_size;
    size_t frame_bytes = (size_t)stream->pcm_channels * stream->bytes_per_sample;

    while (done < total) {
        snd_pcm_sframes_t avail;
        const snd_pcm_channel_area_t *areas;
        snd_pcm_uframes_t offset, frames;
        unsigned char *dst;
        int rc;

        if (__atomic_load_n(&stream->thread_stop, __ATOMIC_ACQUIRE))
            return;
        avail = snd_pcm_avail_update(stream->pcm);
        if (avail < 0) {
            if (avail == -EPIPE) {
                __atomic_add_fetch(&stream->xrun_count, 1, __ATOMIC_RELAXED);
                snd_pcm_prepare(stream->pcm);
                return;
            }
            if (avail == -EAGAIN) {
                snd_pcm_wait(stream->pcm, 100);
                continue;
            }
            fprintf(stderr, "[WineASIO-ALSA] mmap avail failed: %ld %s state=%d\n",
                    (long)avail, snd_strerror((int)avail), (int)snd_pcm_state(stream->pcm));
            __atomic_store_n(&stream->device_lost, TRUE, __ATOMIC_RELEASE);
            __atomic_store_n(&stream->thread_stop, TRUE, __ATOMIC_RELEASE);
            return;
        }
        if (avail < total - done) {
            rc = snd_pcm_wait(stream->pcm, 100);
            if (__atomic_load_n(&stream->thread_stop, __ATOMIC_ACQUIRE))
                return;
            if (rc < 0) {
                if (rc == -EPIPE) {
                    __atomic_add_fetch(&stream->xrun_count, 1, __ATOMIC_RELAXED);
                    snd_pcm_prepare(stream->pcm);
                    return;
                }
                if (rc == -EAGAIN)
                    continue;
                __atomic_store_n(&stream->device_lost, TRUE, __ATOMIC_RELEASE);
                __atomic_store_n(&stream->thread_stop, TRUE, __ATOMIC_RELEASE);
                return;
            }
            continue;
        }
        rc = snd_pcm_mmap_begin(stream->pcm, &areas, &offset, &frames);
        if (rc < 0) {
            if (rc == -EPIPE) {
                __atomic_add_fetch(&stream->xrun_count, 1, __ATOMIC_RELAXED);
                snd_pcm_prepare(stream->pcm);
                return;
            }
            if (rc == -EAGAIN) {
                snd_pcm_wait(stream->pcm, 100);
                continue;
            }
            fprintf(stderr, "[WineASIO-ALSA] mmap begin failed: %d %s\n",
                    rc, snd_strerror(rc));
            __atomic_store_n(&stream->device_lost, TRUE, __ATOMIC_RELEASE);
            __atomic_store_n(&stream->thread_stop, TRUE, __ATOMIC_RELEASE);
            return;
        }
        if (frames > (snd_pcm_uframes_t)(total - done))
            frames = (snd_pcm_uframes_t)(total - done);
        dst = (unsigned char *)areas[0].addr +
              (areas[0].first + offset * areas[0].step) / 8;
        if (have_host)
            convert_output_range(stream, buffer_index, done, dst, (int)frames);
        else
            memset(dst, 0, (size_t)frames * frame_bytes);
        rc = snd_pcm_mmap_commit(stream->pcm, offset, frames);
        if (rc < 0) {
            if (rc == -EPIPE) {
                __atomic_add_fetch(&stream->xrun_count, 1, __ATOMIC_RELAXED);
                snd_pcm_prepare(stream->pcm);
                return;
            }
            fprintf(stderr, "[WineASIO-ALSA] mmap commit failed: %d %s\n",
                    rc, snd_strerror(rc));
            __atomic_store_n(&stream->device_lost, TRUE, __ATOMIC_RELEASE);
            __atomic_store_n(&stream->thread_stop, TRUE, __ATOMIC_RELEASE);
            return;
        }
        done += (int)frames;
        mmap_maybe_start(stream);
    }
}

static void *alsa_thread_proc(void *arg)
{
    AsioStream *stream = arg;
    struct sched_param sp;

    if (stream->rt_priority > 0) {
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = stream->rt_priority;
        pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    }
    if (stream->audio_cpu >= 0) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(stream->audio_cpu, &set);
        if (sched_setaffinity(0, sizeof(set), &set) < 0)
            fprintf(stderr, "[WineASIO-ALSA] sched_setaffinity(cpu %d) failed: %s\n",
                    stream->audio_cpu, strerror(errno));
    }

    while (!__atomic_load_n(&stream->thread_stop, __ATOMIC_ACQUIRE)) {
        UINT32 seq;
        BOOL host_done;

        seq = (UINT32)++stream->cycle_seq;
        stream->buffer_index = (LONG)(seq & 1);
        __atomic_store_n(&stream->sample_position,
                         stream->sample_position + stream->period_size, __ATOMIC_RELAXED);
        __atomic_store_n(&stream->system_time, get_system_time(), __ATOMIC_RELAXED);
        signal_cycle(stream, seq);

        host_done = wait_for_host(stream, seq, stream->period_size);
        if (__atomic_load_n(&stream->thread_stop, __ATOMIC_ACQUIRE))
            break;

        if (stream->use_mmap) {
            write_period_mmap(stream, stream->buffer_index, host_done);
        } else {
        if (host_done)
            convert_output(stream, stream->buffer_index);
        else
            memset(stream->alsa_buf, 0, stream->alsa_buf_size);

        {
            unsigned char *p = stream->alsa_buf;
            int left = stream->period_size;
            while (left > 0) {
                snd_pcm_sframes_t n = snd_pcm_writei(stream->pcm, p, left);
                if (n < 0) {
                    if (__atomic_load_n(&stream->thread_stop, __ATOMIC_ACQUIRE))
                        break;
                    fprintf(stderr, "[WineASIO-ALSA] write failed: %ld %s state=%d\n",
                            (long)n, snd_strerror((int)n),
                            (int)snd_pcm_state(stream->pcm));
                    if (n == -EPIPE) {
                        __atomic_add_fetch(&stream->xrun_count, 1, __ATOMIC_RELAXED);
                        snd_pcm_prepare(stream->pcm);
                        break;
                    }
                    if (n == -EAGAIN) {
                        snd_pcm_wait(stream->pcm, 100);
                        continue;
                    }
                    __atomic_store_n(&stream->device_lost, TRUE, __ATOMIC_RELEASE);
                    __atomic_store_n(&stream->thread_stop, TRUE, __ATOMIC_RELEASE);
                    break;
                }
                if (n == 0)
                    break;
                p += (size_t)n * stream->pcm_channels * stream->bytes_per_sample;
                left -= (int)n;
            }
        }
        }
    }
    return NULL;
}

static void apply_sw_params(AsioStream *stream, snd_pcm_uframes_t period,
                            snd_pcm_uframes_t buffer_size)
{
    snd_pcm_sw_params_t *sw;

    if (!stream->pcm)
        return;
    snd_pcm_sw_params_alloca(&sw);
    if (snd_pcm_sw_params_current(stream->pcm, sw) < 0)
        return;
    snd_pcm_sw_params_set_avail_min(stream->pcm, sw, period);
    snd_pcm_sw_params_set_start_threshold(stream->pcm, sw,
                                         buffer_size > period ? buffer_size - period
                                                              : period);
    snd_pcm_sw_params_set_stop_threshold(stream->pcm, sw, buffer_size);
    snd_pcm_sw_params(stream->pcm, sw);
}

static int configure_pcm(AsioStream *stream, int rate, BOOL update_fields)
{
    snd_pcm_hw_params_t *params;
    snd_pcm_uframes_t period;
    unsigned int periods;
    snd_pcm_uframes_t buffer_size;
    int rc;
    unsigned int actual_rate;

    if (!stream->pcm)
        return -EINVAL;

    /* A configured PCM must be freed before its constraints can be queried
     * and set to a different rate. */
    snd_pcm_hw_free(stream->pcm);
    stream->pcm_configured = FALSE;

    snd_pcm_hw_params_alloca(&params);
    if ((rc = snd_pcm_hw_params_any(stream->pcm, params)) < 0) goto fail;
    {
        snd_pcm_access_t access = stream->use_mmap ? SND_PCM_ACCESS_MMAP_INTERLEAVED
                                                   : SND_PCM_ACCESS_RW_INTERLEAVED;
        rc = snd_pcm_hw_params_set_access(stream->pcm, params, access);
        if (rc < 0 && stream->use_mmap) {
            fprintf(stderr, "[WineASIO-ALSA] mmap access rejected for '%s', falling back to RW\n",
                    stream->device);
            stream->use_mmap = FALSE;
            rc = snd_pcm_hw_params_set_access(stream->pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED);
        }
        if (rc < 0) goto fail;
    }
    if ((rc = snd_pcm_hw_params_set_format(stream->pcm, params, stream->pcm_format)) < 0) goto fail;
    if ((rc = snd_pcm_hw_params_set_channels(stream->pcm, params, stream->pcm_channels)) < 0) goto fail;
    if ((rc = snd_pcm_hw_params_set_rate(stream->pcm, params, (unsigned int)rate, 0)) < 0) goto fail;

    period = stream->period_size > 0 ? (snd_pcm_uframes_t)stream->period_size : 256;
    if ((rc = snd_pcm_hw_params_set_period_size(stream->pcm, params, period, 0)) < 0) {
        snd_pcm_uframes_t near = period;
        rc = snd_pcm_hw_params_set_period_size_near(stream->pcm, params, &near, 0);
        if (rc < 0) goto fail;
    }
    periods = stream->periods > 0 ? (unsigned int)stream->periods : 4;
    if ((rc = snd_pcm_hw_params_set_periods(stream->pcm, params, periods, 0)) < 0) {
        unsigned int near = periods;
        rc = snd_pcm_hw_params_set_periods_near(stream->pcm, params, &near, 0);
        if (rc < 0) goto fail;
    }

    if ((rc = snd_pcm_hw_params(stream->pcm, params)) < 0) goto fail;
    snd_pcm_hw_params_get_rate(params, &actual_rate, 0);
    if ((int)actual_rate != rate) { rc = -EINVAL; goto fail; }
    snd_pcm_hw_params_get_period_size(params, &period, 0);
    snd_pcm_hw_params_get_periods(params, &periods, 0);
    snd_pcm_hw_params_get_buffer_size(params, &buffer_size);
    apply_sw_params(stream, period, buffer_size);
    stream->pcm_configured = TRUE;

    if (update_fields) {
        stream->sample_rate = rate;
        stream->period_size = (int)period;
        stream->periods = (int)periods;
        stream->buffer_size = (int)buffer_size;
        stream->alsa_buf_size = (size_t)period * stream->pcm_channels * stream->bytes_per_sample;
        free(stream->alsa_buf);
        stream->alsa_buf = alloc_alsa_buf(stream->alsa_buf_size, stream->buffer_align);
        if (!stream->alsa_buf)
            return -ENOMEM;
    }
    if ((rc = snd_pcm_prepare(stream->pcm)) < 0) goto fail;
    return 0;

fail:
    return rc;
}

/* Query supported rates from ALSA's constraint set without committing
 * hw_params. On USB audio devices every snd_pcm_hw_params() can reconfigure
 * the clock/interface (about 0.5 s per rate on XMOS and audible clicks), so
 * probing by actually configuring all candidate rates delayed every first
 * playback by several seconds. */
static int query_supported_rates(AsioStream *stream)
{
    int rate_candidates[] = { 44100, 48000, 96000, 88200, 176400, 192000, 32000, 384000 };
    snd_pcm_hw_params_t *params;
    int i, rc;

    snd_pcm_hw_params_alloca(&params);
    if ((rc = snd_pcm_hw_params_any(stream->pcm, params)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_access(stream->pcm, params,
                                           SND_PCM_ACCESS_RW_INTERLEAVED)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_format(stream->pcm, params, stream->pcm_format)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_channels(stream->pcm, params, stream->pcm_channels)) < 0)
        return rc;

    stream->hw_rate_count = 0;
    for (i = 0; i < (int)(sizeof(rate_candidates) / sizeof(rate_candidates[0])); i++) {
        int rate = rate_candidates[i];
        if (stream->hw_rate_count < MAX_RATES &&
            snd_pcm_hw_params_test_rate(stream->pcm, params, (unsigned int)rate, 0) == 0)
            stream->hw_rates[stream->hw_rate_count++] = rate;
    }
    return 0;
}

/* Resolve the preferred period/periods against the PCM constraints without
 * committing hw_params, so GetBufferSize() still reports the value the
 * device would actually use. */
static int query_period_constraints(AsioStream *stream, int rate)
{
    snd_pcm_hw_params_t *params;
    snd_pcm_uframes_t period, buffer_size;
    unsigned int periods;
    int rc;

    snd_pcm_hw_params_alloca(&params);
    if ((rc = snd_pcm_hw_params_any(stream->pcm, params)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_access(stream->pcm, params,
                                           SND_PCM_ACCESS_RW_INTERLEAVED)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_format(stream->pcm, params, stream->pcm_format)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_channels(stream->pcm, params, stream->pcm_channels)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_rate(stream->pcm, params, (unsigned int)rate, 0)) < 0)
        return rc;

    period = stream->period_size > 0 ? (snd_pcm_uframes_t)stream->period_size : 256;
    if ((rc = snd_pcm_hw_params_set_period_size(stream->pcm, params, period, 0)) < 0) {
        snd_pcm_uframes_t near = period;
        if ((rc = snd_pcm_hw_params_set_period_size_near(stream->pcm, params, &near, 0)) < 0)
            return rc;
        period = near;
    }
    periods = stream->periods > 0 ? (unsigned int)stream->periods : 4;
    if ((rc = snd_pcm_hw_params_set_periods(stream->pcm, params, periods, 0)) < 0) {
        unsigned int near = periods;
        if ((rc = snd_pcm_hw_params_set_periods_near(stream->pcm, params, &near, 0)) < 0)
            return rc;
        periods = near;
    }
    if ((rc = snd_pcm_hw_params_get_buffer_size(params, &buffer_size)) < 0)
        return rc;
    stream->period_size = (int)period;
    stream->periods = (int)periods;
    stream->buffer_size = (int)buffer_size;
    return 0;
}

static int choose_format(AsioStream *stream)
{
    snd_pcm_hw_params_t *params;
    int rc;
    const snd_pcm_format_t choices[] = {
        SND_PCM_FORMAT_S32_LE,
        SND_PCM_FORMAT_S24_3LE,
        SND_PCM_FORMAT_S24_LE,
        SND_PCM_FORMAT_S16_LE,
    };

    snd_pcm_hw_params_alloca(&params);
    if ((rc = snd_pcm_hw_params_any(stream->pcm, params)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_access(stream->pcm, params,
                                           SND_PCM_ACCESS_RW_INTERLEAVED)) < 0)
        return rc;
    if ((rc = snd_pcm_hw_params_set_channels(stream->pcm, params, 2)) < 0)
        return rc;
    for (size_t i = 0; i < sizeof(choices) / sizeof(choices[0]); i++) {
        if (snd_pcm_hw_params_test_format(stream->pcm, params, choices[i]) == 0) {
            stream->pcm_format = choices[i];
            stream->bytes_per_sample = snd_pcm_format_physical_width(choices[i]) / 8;
            return 0;
        }
    }
    return -EINVAL;
}

static AsioStream *handle_to_stream(asio_handle h)
{
    return (AsioStream *)(UINT_PTR)h;
}

static int open_alsa_device(AsioStream *stream)
{
    int i, rc, initial_rate = 0;
    int card = card_index_from_device(stream->device);

    stream->pcm_configured = FALSE;
    if (stream->reserve_pid <= 0)
        stream->reserve_pid = start_device_reservation(card);
    for (i = 0; i < 40; i++) {
        rc = snd_pcm_open(&stream->pcm, stream->device, SND_PCM_STREAM_PLAYBACK, 0);
        if (rc == 0)
            break;
        if (rc != -EBUSY)
            break;
        usleep(50000);
    }
    if (rc < 0) {
        ERR("ALSA open '%s' failed: %s\n", stream->device, snd_strerror(rc));
        stop_device_reservation(stream);
        return rc;
    }
    rc = choose_format(stream);
    if (rc < 0) {
        ERR("ALSA format/channel selection failed: %s\n", snd_strerror(rc));
        snd_pcm_close(stream->pcm);
        stream->pcm = NULL;
        stop_device_reservation(stream);
        return rc;
    }

    rc = query_supported_rates(stream);
    if (rc < 0) {
        ERR("ALSA rate query failed: %s\n", snd_strerror(rc));
        snd_pcm_close(stream->pcm);
        stream->pcm = NULL;
        stop_device_reservation(stream);
        return rc;
    }
    if (stream->is_bluealsa) {
        /* BlueALSA's ALSA plugin accepts many rates but the A2DP transport
         * has one current sampling frequency; changing it can renegotiate
         * the codec or fail.  Expose only the transport's actual rate so the
         * ASIO endpoint behaves like a fixed-format exclusive device. */
        stream->hw_rate_count = 1;
        stream->hw_rates[0] = stream->bt_rate;
    }
    if (!stream->hw_rate_count) {
        ERR("ALSA device '%s' has no usable rate\n", stream->device);
        snd_pcm_close(stream->pcm);
        stream->pcm = NULL;
        stop_device_reservation(stream);
        return -EINVAL;
    }
    if (stream->sample_rate > 0 &&
        rate_list_contains(stream->hw_rates, stream->hw_rate_count, stream->sample_rate)) {
        initial_rate = stream->sample_rate;
    } else {
        for (i = 0; i < stream->hw_rate_count; i++)
            if (stream->hw_rates[i] == 48000) initial_rate = 48000;
        if (!initial_rate) initial_rate = stream->hw_rates[0];
    }
    rc = query_period_constraints(stream, initial_rate);
    if (rc < 0) {
        ERR("ALSA period query failed: %s\n", snd_strerror(rc));
        snd_pcm_close(stream->pcm);
        stream->pcm = NULL;
        stop_device_reservation(stream);
        return rc;
    }
    /* Defer the first hw_params until SetSampleRate() or Start(). Configuring
     * here just to have a default rate makes the device switch clocks twice
     * (once at Init and again when the host selects the track's rate). */
    stream->sample_rate = initial_rate;
    __atomic_store_n(&stream->device_lost, FALSE, __ATOMIC_RELEASE);
    return 0;
}

static NTSTATUS asio_init(void *args)
{
    struct asio_init_params *params = args;
    AsioStream *stream;
    int rc;

    stream = calloc(1, sizeof(*stream));
    if (!stream) {
        params->result = ASE_NoMemory;
        return STATUS_SUCCESS;
    }
    stream->num_inputs = 0;
    stream->num_outputs = MAX_OUTPUTS;
    stream->pcm_channels = 2;
    stream->period_size = settings_get_int("period_frames", 256);
    if (stream->period_size < 16 || stream->period_size > 8192)
        stream->period_size = 256;
    stream->periods = settings_get_int("periods", 4);
    if (stream->periods < 1 || stream->periods > 16)
        stream->periods = 4;
    stream->rt_priority = settings_get_int("rt_priority", 80);
    if (stream->rt_priority < 0 || stream->rt_priority > 99)
        stream->rt_priority = 80;
    stream->audio_cpu = settings_get_int("audio_cpu", -1);
    {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (stream->audio_cpu < -1 || (ncpu > 0 && stream->audio_cpu >= ncpu))
            stream->audio_cpu = -1;
    }
    stream->callback_cpu = settings_get_int("callback_cpu", -1);
    {
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        if (stream->callback_cpu < -1 || (ncpu > 0 && stream->callback_cpu >= ncpu))
            stream->callback_cpu = -1;
    }
    stream->buffer_align = settings_get_int("buffer_align", 0);
    if (stream->buffer_align != 64)
        stream->buffer_align = 0;
    stream->use_mmap = settings_get_int("use_mmap", 0) ? TRUE : FALSE;
    stream->state = Loaded;

    if (params->config.sink[0])
        snprintf(stream->device, sizeof(stream->device), "%s", params->config.sink);
    else
        resolve_default_device(stream->device, sizeof(stream->device));
    if (device_is_bluealsa(stream->device)) {
        int min_period;
        stream->is_bluealsa = TRUE;
        if (!parse_bluealsa_mac(stream->device, stream->bt_mac, sizeof(stream->bt_mac))) {
            ERR("Invalid BlueALSA device '%s'\n", stream->device);
            free(stream);
            params->result = ASE_InvalidParameter;
            return STATUS_SUCCESS;
        }
        /* Initialization is also used by hosts to enumerate ASIO drivers.
         * Do not switch the A2DP provider here: a Bluetooth Init must be
         * cheap and side-effect free.  Acquire/open happens at SetSampleRate
         * or Start instead. */
        stream->bt_rate = bt_fixed_rate();
        stream->sample_rate = stream->bt_rate;
        stream->hw_rate_count = 1;
        stream->hw_rates[0] = stream->bt_rate;
        min_period = (stream->bt_rate + 99) / 100; /* BlueALSA 10 ms minimum */
        if (stream->period_size < min_period)
            stream->period_size = min_period;
        stream->buffer_size = stream->period_size * stream->periods;
    } else {
        rc = open_alsa_device(stream);
        if (rc < 0) {
            free(stream->alsa_buf);
            free(stream);
            params->result = (rc == -EBUSY || rc == -ENODEV) ? ASE_NotPresent
                                                              : ASE_HWMalfunction;
            return STATUS_SUCCESS;
        }
    }

    pthread_mutex_init(&stream->callback_lock, NULL);
    stream->event_fd = eventfd(0, EFD_NONBLOCK);
    if (stream->event_fd < 0) {
        snd_pcm_close(stream->pcm);
        btctl_release(stream);
        stop_device_reservation(stream);
        free(stream->alsa_buf);
        free(stream);
        params->result = ASE_HWMalfunction;
        return STATUS_SUCCESS;
    }
    stream->state = Initialized;
    params->handle = (asio_handle)(UINT_PTR)stream;
    params->input_channels = 0;
    params->output_channels = MAX_OUTPUTS;
    params->sample_rate = stream->sample_rate;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_exit(void *args)
{
    struct asio_exit_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) {
        params->result = ASE_InvalidParameter;
        return STATUS_SUCCESS;
    }
    if (stream->thread_started) {
        __atomic_store_n(&stream->thread_stop, TRUE, __ATOMIC_RELEASE);
        stream->state = Prepared;
        __atomic_store_n(&stream->host_attached, FALSE, __ATOMIC_RELEASE);
        wake_rt_thread(stream);
        if (stream->pcm)
            snd_pcm_drop(stream->pcm);
        pthread_join(stream->audio_thread, NULL);
        stream->thread_started = FALSE;
    }
    if (stream->pcm) {
        snd_pcm_close(stream->pcm);
        stream->pcm = NULL;
    }
    stream->pcm_configured = FALSE;
    if (stream->is_bluealsa)
        btctl_release(stream);
    stop_device_reservation(stream);
    if (stream->event_fd >= 0) close(stream->event_fd);
    pthread_mutex_destroy(&stream->callback_lock);
    free(stream->alsa_buf);
    free(stream);
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_start(void *args)
{
    struct asio_start_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);
    pthread_t thread;

    if (!stream || stream->state != Prepared) {
        params->result = ASE_InvalidMode;
        return STATUS_SUCCESS;
    }
    if (stream->rate_rejected) {
        params->result = ASE_NoClock;
        return STATUS_SUCCESS;
    }
    if (stream->thread_started) {
        params->result = ASE_InvalidMode;
        return STATUS_SUCCESS;
    }
    /* Re-apply the configured root-level tuning as early as possible: the
     * detached helper runs alongside PCM setup instead of after the audio
     * thread has already started. */
    ctl_apply_tuning_async();
    if (__atomic_load_n(&stream->device_lost, __ATOMIC_ACQUIRE) || !stream->pcm) {
        if (stream->pcm) {
            snd_pcm_close(stream->pcm);
            stream->pcm = NULL;
        }
        stream->pcm_configured = FALSE;
        stop_device_reservation(stream);
        if (stream->is_bluealsa) {
            if (btctl_acquire(stream) < 0) {
                params->result = ASE_NotPresent;
                return STATUS_SUCCESS;
            }
        }
        if (open_alsa_device(stream) < 0) {
            free(stream->alsa_buf);
            stream->alsa_buf = NULL;
            stream->alsa_buf_size = 0;
            params->result = ASE_HWMalfunction;
            return STATUS_SUCCESS;
        }
    }
    if (!stream->pcm_configured) {
        int rc = configure_pcm(stream, stream->sample_rate, TRUE);
        if (rc < 0) {
            ERR("ALSA start configure failed: %s\n", snd_strerror(rc));
            params->result = ASE_HWMalfunction;
            return STATUS_SUCCESS;
        }
    }
    if (stream->alsa_buf && stream->alsa_buf_size > 0) {
        memset(stream->alsa_buf, 0, stream->alsa_buf_size);
        mlock(stream->alsa_buf, stream->alsa_buf_size);
    }
    if (snd_pcm_prepare(stream->pcm) < 0) {
        params->result = ASE_HWMalfunction;
        return STATUS_SUCCESS;
    }
    if (stream->use_mmap) {
        int i, n = stream->periods > 1 ? stream->periods - 1 : 0;
        __atomic_store_n(&stream->thread_stop, FALSE, __ATOMIC_RELEASE);
        for (i = 0; i < n; i++)
            write_period_mmap(stream, 0, FALSE);
    } else {
        write_silence(stream, stream->periods > 1 ? stream->periods - 1 : 0);
    }
    stream->buffer_index = 0;
    stream->cycle_seq = 0;
    stream->done_seq = 0;
    stream->sample_position = 0;
    stream->system_time = get_system_time();
    stream->buffer_switch_pending = FALSE;
    stream->host_attached = FALSE;
    __atomic_store_n(&stream->thread_stop, FALSE, __ATOMIC_RELEASE);
    stream->state = Running;
    if (pthread_create(&thread, NULL, alsa_thread_proc, stream) != 0) {
        stream->state = Prepared;
        params->result = ASE_HWMalfunction;
        return STATUS_SUCCESS;
    }
    stream->audio_thread = thread;
    stream->thread_started = TRUE;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_stop(void *args)
{
    struct asio_stop_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream || stream->state != Running) {
        params->result = ASE_InvalidMode;
        return STATUS_SUCCESS;
    }
    stream->state = Prepared;
    __atomic_store_n(&stream->thread_stop, TRUE, __ATOMIC_RELEASE);
    __atomic_store_n(&stream->host_attached, FALSE, __ATOMIC_RELEASE);
    wake_rt_thread(stream);
    if (stream->pcm)
        snd_pcm_drop(stream->pcm);
    if (stream->thread_started) {
        pthread_join(stream->audio_thread, NULL);
        stream->thread_started = FALSE;
    }
    if (stream->is_bluealsa) {
        /* Keep the BlueALSA/A2DP owner alive during a short grace period so
         * a host track change (Stop -> Start) does not reconnect Bluetooth.
         * The helper releases the transport if no Start arrives in time. */
        if (stream->pcm) {
            snd_pcm_close(stream->pcm);
            stream->pcm = NULL;
        }
        stream->pcm_configured = FALSE;
        btctl_stop_grace(stream);
    } else if (__atomic_load_n(&stream->device_lost, __ATOMIC_ACQUIRE)) {
        if (stream->pcm) {
            snd_pcm_close(stream->pcm);
            stream->pcm = NULL;
        }
        stream->pcm_configured = FALSE;
        stop_device_reservation(stream);
    } else if (stream->pcm) {
        snd_pcm_prepare(stream->pcm);
    }
    {
        UINT32 xruns = __atomic_exchange_n(&stream->xrun_count, 0, __ATOMIC_RELAXED);
        write_stream_status(stream, xruns);
        if (xruns)
            fprintf(stderr, "[WineASIO-ALSA] xruns: %u\n", xruns);
    }
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_get_channels(void *args)
{
    struct asio_get_channels_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    params->num_inputs = 0;
    params->num_outputs = MAX_OUTPUTS;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_get_latencies(void *args)
{
    struct asio_get_latencies_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    params->input_latency = 0;
    params->output_latency = stream->buffer_size;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_get_buffer_size(void *args)
{
    struct asio_get_buffer_size_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    params->min_size = params->max_size = params->preferred_size = stream->period_size;
    params->granularity = 0;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_can_sample_rate(void *args)
{
    struct asio_can_sample_rate_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);
    int rate;

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    rate = (int)(params->sample_rate + 0.5);
    if (params->sample_rate <= 0 ||
        params->sample_rate - rate > 1e-6 || rate - params->sample_rate > 1e-6) {
        params->result = ASE_InvalidParameter;
        return STATUS_SUCCESS;
    }
    params->result = rate_list_contains(stream->hw_rates, stream->hw_rate_count, rate)
                     ? ASE_OK : ASE_NoClock;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_get_sample_rate(void *args)
{
    struct asio_get_sample_rate_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    params->sample_rate = stream->sample_rate;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_set_sample_rate(void *args)
{
    struct asio_set_sample_rate_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);
    int rate, rc;

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    rate = (int)(params->sample_rate + 0.5);
    if (params->sample_rate <= 0 ||
        params->sample_rate - rate > 1e-6 || rate - params->sample_rate > 1e-6) {
        params->result = ASE_InvalidParameter;
        return STATUS_SUCCESS;
    }
    if (!rate_list_contains(stream->hw_rates, stream->hw_rate_count, rate)) {
        /* Remember the host's last committed-rate failure.  Some ASIO hosts
         * still call Start() after SetSampleRate() returns ASE_NoClock; fail
         * that Start immediately instead of entering a blocking acquire. */
        stream->rate_rejected = TRUE;
        params->result = ASE_NoClock;
        return STATUS_SUCCESS;
    }
    stream->rate_rejected = FALSE;
    if (stream->state == Running) {
        params->result = ASE_InvalidMode;
        return STATUS_SUCCESS;
    }
    if (stream->is_bluealsa && !stream->pcm) {
        /* Init is intentionally lazy.  SetSampleRate is the first point where
         * the host commits to a playback format, so acquire BlueALSA and open
         * the PCM here; Start() can also do it if SetSampleRate was skipped. */
        if (btctl_acquire(stream) < 0) {
            params->result = ASE_NotPresent;
            return STATUS_SUCCESS;
        }
        if (open_alsa_device(stream) < 0) {
            params->result = ASE_HWMalfunction;
            return STATUS_SUCCESS;
        }
        stream->sample_rate = rate;
    }
    if (rate == stream->sample_rate && stream->pcm_configured) {
        params->result = ASE_OK;
        return STATUS_SUCCESS;
    }
    rc = configure_pcm(stream, rate, TRUE);
    if (rc < 0) {
        params->result = ASE_NoClock;
        return STATUS_SUCCESS;
    }
    stream->sample_rate = rate;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_get_channel_info(void *args)
{
    struct asio_get_channel_info_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);
    int ch;

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    if (params->info.is_input) {
        params->result = ASE_InvalidParameter;
        return STATUS_SUCCESS;
    }
    ch = params->info.channel;
    if (ch < 0 || ch >= MAX_OUTPUTS) {
        params->result = ASE_InvalidParameter;
        return STATUS_SUCCESS;
    }
    params->info.is_active = stream->outputs[ch].active;
    params->info.channel_group = 0;
    params->info.sample_type = ASIOSTInt32LSB;
    snprintf(params->info.name, sizeof(params->info.name), "out_%d", ch + 1);
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_create_buffers(void *args)
{
    struct asio_create_buffers_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);
    struct asio_buffer_info *infos = params->buffer_infos;
    int i;

    if (!stream || stream->state < Initialized || !infos || params->num_channels <= 0) {
        params->result = ASE_InvalidParameter;
        return STATUS_SUCCESS;
    }
    for (i = 0; i < MAX_OUTPUTS; i++) {
        stream->outputs[i].active = FALSE;
        stream->outputs[i].pe_buffer[0] = stream->outputs[i].pe_buffer[1] = NULL;
    }
    for (i = 0; i < params->num_channels; i++) {
        int ch;
        if (infos[i].is_input)
            continue;
        ch = (int)infos[i].channel_num;
        if (ch < 0 || ch >= MAX_OUTPUTS) {
            params->result = ASE_InvalidParameter;
            return STATUS_SUCCESS;
        }
        stream->outputs[ch].active = TRUE;
        stream->outputs[ch].pe_buffer[0] = (void *)(UINT_PTR)infos[i].buffer_ptr[0];
        stream->outputs[ch].pe_buffer[1] = (void *)(UINT_PTR)infos[i].buffer_ptr[1];
        snprintf(stream->outputs[ch].name, sizeof(stream->outputs[ch].name), "out_%d", ch + 1);
    }
    stream->state = Prepared;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_dispose_buffers(void *args)
{
    struct asio_dispose_buffers_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);
    int i;

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    for (i = 0; i < MAX_OUTPUTS; i++) {
        stream->outputs[i].active = FALSE;
        stream->outputs[i].pe_buffer[0] = stream->outputs[i].pe_buffer[1] = NULL;
    }
    stream->state = Initialized;
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_output_ready(void *args)
{
    struct asio_output_ready_params *params = args;
    params->result = ASE_NotPresent;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_get_sample_position(void *args)
{
    struct asio_get_sample_position_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    if (__atomic_load_n(&stream->device_lost, __ATOMIC_ACQUIRE)) {
        params->result = ASE_HWMalfunction;
        return STATUS_SUCCESS;
    }
    params->sample_position = __atomic_load_n(&stream->sample_position, __ATOMIC_RELAXED);
    params->system_time = __atomic_load_n(&stream->system_time, __ATOMIC_RELAXED);
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_get_callback(void *args)
{
    struct asio_get_callback_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    params->buffer_switch_ready = __atomic_load_n(&stream->buffer_switch_pending, __ATOMIC_ACQUIRE);
    params->buffer_index = (LONG)(__atomic_load_n(&stream->pending_cycle, __ATOMIC_RELAXED) & 1);
    params->direct_process = TRUE;
    params->time_info.speed = 1.0;
    params->time_info.system_time = __atomic_load_n(&stream->system_time, __ATOMIC_RELAXED);
    params->time_info.sample_position = __atomic_load_n(&stream->sample_position, __ATOMIC_RELAXED);
    params->time_info.sample_rate = stream->sample_rate;
    params->time_info.flags = 0x7;
    if (params->buffer_switch_ready)
        __atomic_store_n(&stream->buffer_switch_pending, FALSE, __ATOMIC_RELAXED);

    pthread_mutex_lock(&stream->callback_lock);
    params->sample_rate_changed = stream->sample_rate_changed;
    params->new_sample_rate = stream->new_sample_rate;
    params->reset_request = stream->reset_request;
    params->resync_request = FALSE;
    params->latency_changed = stream->latency_changed;
    stream->sample_rate_changed = FALSE;
    stream->reset_request = FALSE;
    stream->latency_changed = FALSE;
    pthread_mutex_unlock(&stream->callback_lock);
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_wait_callback(void *args)
{
    struct asio_wait_callback_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);
    INT64 cycle;

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    if (stream->callback_cpu >= 0 && !stream->callback_affinity_set) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(stream->callback_cpu, &set);
        sched_setaffinity(0, sizeof(set), &set);
        stream->callback_affinity_set = TRUE;
    }
    __atomic_store_n(&stream->host_attached, TRUE, __ATOMIC_RELEASE);
    {
        struct pollfd pfd = { .fd = stream->event_fd, .events = POLLIN };
        int ret = poll(&pfd, 1, params->timeout_ms > 0 ? params->timeout_ms : 10);
        if (ret > 0) {
            uint64_t val;
            eventfd_read(stream->event_fd, &val);
        }
    }
    params->buffer_switch_ready = __atomic_load_n(&stream->buffer_switch_pending, __ATOMIC_ACQUIRE);
    cycle = __atomic_load_n(&stream->pending_cycle, __ATOMIC_RELAXED);
    params->buffer_index = (LONG)(cycle & 1);
    params->seq = (UINT32)(cycle >> 1);
    params->direct_process = TRUE;
    params->time_info.speed = 1.0;
    params->time_info.system_time = __atomic_load_n(&stream->system_time, __ATOMIC_RELAXED);
    params->time_info.sample_position = __atomic_load_n(&stream->sample_position, __ATOMIC_RELAXED);
    params->time_info.sample_rate = stream->sample_rate;
    params->time_info.flags = 0x7;
    if (params->buffer_switch_ready)
        __atomic_store_n(&stream->buffer_switch_pending, FALSE, __ATOMIC_RELAXED);
    pthread_mutex_lock(&stream->callback_lock);
    params->sample_rate_changed = stream->sample_rate_changed;
    params->new_sample_rate = stream->new_sample_rate;
    params->reset_request = stream->reset_request;
    params->resync_request = FALSE;
    params->latency_changed = stream->latency_changed;
    stream->sample_rate_changed = FALSE;
    stream->reset_request = FALSE;
    stream->latency_changed = FALSE;
    pthread_mutex_unlock(&stream->callback_lock);
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_callback_done(void *args)
{
    struct asio_callback_done_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    if (params->detach)
        __atomic_store_n(&stream->host_attached, FALSE, __ATOMIC_RELEASE);
    else
        __atomic_store_n(&stream->done_seq, params->seq, __ATOMIC_RELEASE);
    wake_rt_thread(stream);
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static const char *panel_path(void)
{
    static char path[PATH_MAX];
    const char *env = getenv("WINEASIO_PANEL");
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    const char *fixed[] = {
        "/usr/local/lib/wineasio/wineasio-panel",
        "/usr/lib/wineasio/wineasio-panel",
        "/usr/local/lib/wineasio/tools/wineasio-panel",
        "/usr/lib/wineasio/tools/wineasio-panel",
    };
    size_t i;

    if (env && env[0] && access(env, X_OK) == 0)
        return env;
    if (xdg && xdg[0])
        snprintf(path, sizeof(path), "%s/wineasio/bin/wineasio-panel", xdg);
    else if (home && home[0])
        snprintf(path, sizeof(path), "%s/.config/wineasio/bin/wineasio-panel", home);
    else
        path[0] = '\0';
    if (path[0] && access(path, X_OK) == 0)
        return path;
    for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
        if (access(fixed[i], X_OK) == 0)
            return fixed[i];
    }
    return "wineasio-panel";
}

static NTSTATUS asio_control_panel(void *args)
{
    struct asio_control_panel_params *params = args;
    const char *path = panel_path();
    pid_t pid = fork();

    if (pid < 0) {
        params->result = ASE_HWMalfunction;
        return STATUS_SUCCESS;
    }
    if (pid == 0) {
        int fd;
        setsid();
        fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO)
                close(fd);
        }
        if (strchr(path, '/'))
            execl(path, "wineasio-panel", (char *)NULL);
        else
            execlp(path, "wineasio-panel", (char *)NULL);
        _exit(127);
    }
    params->result = ASE_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS asio_future(void *args)
{
    struct asio_future_params *params = args;
    AsioStream *stream = handle_to_stream(params->handle);

    if (!stream) { params->result = ASE_InvalidParameter; return STATUS_SUCCESS; }
    switch (params->selector) {
    case kAsioCanTimeInfo:
    case kAsioCanTimeCode:
    case kAsioEnableTimeCodeRead:
    case kAsioDisableTimeCodeRead:
        params->result = ASE_SUCCESS;
        break;
    default:
        params->result = ASE_NotPresent;
        break;
    }
    return STATUS_SUCCESS;
}

__attribute__((visibility("default")))
const unixlib_entry_t __wine_unix_call_funcs[] =
{
    asio_init,
    asio_exit,
    asio_start,
    asio_stop,
    asio_get_channels,
    asio_get_latencies,
    asio_get_buffer_size,
    asio_can_sample_rate,
    asio_get_sample_rate,
    asio_set_sample_rate,
    asio_get_channel_info,
    asio_create_buffers,
    asio_dispose_buffers,
    asio_output_ready,
    asio_get_sample_position,
    asio_get_callback,
    asio_wait_callback,
    asio_callback_done,
    asio_control_panel,
    asio_future,
};
C_ASSERT(ARRAYSIZE(__wine_unix_call_funcs) == unix_funcs_count);

#ifdef _WIN64
__attribute__((visibility("default")))
const unixlib_entry_t __wine_unix_call_wow64_funcs[] =
{
    asio_init,
    asio_exit,
    asio_start,
    asio_stop,
    asio_get_channels,
    asio_get_latencies,
    asio_get_buffer_size,
    asio_can_sample_rate,
    asio_get_sample_rate,
    asio_set_sample_rate,
    asio_get_channel_info,
    asio_create_buffers,
    asio_dispose_buffers,
    asio_output_ready,
    asio_get_sample_position,
    asio_get_callback,
    asio_wait_callback,
    asio_callback_done,
    asio_control_panel,
    asio_future,
};
C_ASSERT(ARRAYSIZE(__wine_unix_call_wow64_funcs) == unix_funcs_count);
#endif
