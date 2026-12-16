/*
 * uc-krun: isolated Hypervisor.framework helper spawning Debian 13 via libkrun
 * with optional virtio-gpu Venus 3D acceleration, uc-egress netdev,
 * multiport virtio-console channels (uc.mux, uc.pkg, uc.print), and an
 * optional uc.audio PipeWire-to-CoreAudio (AudioToolbox) PCM bridge.
 */
#include <AudioToolbox/AudioToolbox.h>
#include <errno.h>
#include <libkrun.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define UC_AUDIO_RATE 48000
#define UC_AUDIO_CHANNELS 2
#define UC_AUDIO_FRAME_BYTES 4
#define UC_AUDIO_RING_BYTES (UC_AUDIO_RATE * UC_AUDIO_FRAME_BYTES)
#define UC_AUDIO_AQ_BUF_BYTES 8192
#define UC_AUDIO_AQ_BUFS 3

static volatile sig_atomic_t g_shutdown_fd = -1;

typedef struct {
    int fd;
    pthread_mutex_t mu;
    uint8_t ring[UC_AUDIO_RING_BYTES];
    size_t rpos;
    size_t wpos;
    size_t avail;
    uint8_t tail[UC_AUDIO_FRAME_BYTES];
    size_t tail_len;
    uint64_t pcm_bytes;
    uint64_t nonzero_frames;
    bool stop;
    bool null_sink;
    bool active;
    bool printed;
} uc_audio_state_t;

static uc_audio_state_t g_audio = {
    .fd = -1,
    .mu = PTHREAD_MUTEX_INITIALIZER,
};

static size_t fmt_u64_dec(char *dst, uint64_t v) {
    char tmp[24];
    size_t n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    } while (v != 0 && n < sizeof(tmp));
    for (size_t i = 0; i < n; i++) {
        dst[i] = tmp[n - 1 - i];
    }
    return n;
}

static void write_audio_stats_fd(int fd, const char *prefix) {
    if (!g_audio.active) return;
    uint64_t bytes = __atomic_load_n(&g_audio.pcm_bytes, __ATOMIC_SEQ_CST);
    uint64_t nonzero = __atomic_load_n(&g_audio.nonzero_frames, __ATOMIC_SEQ_CST);
    char buf[160];
    size_t pos = 0;
    const char *p = prefix;
    while (*p && pos + 1 < sizeof(buf)) buf[pos++] = *p++;
    const char *m1 = " pcm_bytes=";
    while (*m1 && pos + 1 < sizeof(buf)) buf[pos++] = *m1++;
    if (pos + 24 < sizeof(buf)) pos += fmt_u64_dec(buf + pos, bytes);
    const char *m2 = " nonzero_frames=";
    while (*m2 && pos + 1 < sizeof(buf)) buf[pos++] = *m2++;
    if (pos + 24 < sizeof(buf)) pos += fmt_u64_dec(buf + pos, nonzero);
    if (pos < sizeof(buf)) buf[pos++] = '\n';
    ssize_t w = write(fd, buf, pos);
    (void)w;
}

static void print_audio_stats_once(void) {
    if (!g_audio.active) return;
    if (__atomic_exchange_n(&g_audio.printed, true, __ATOMIC_SEQ_CST)) return;
    write_audio_stats_fd(STDERR_FILENO, "[UC-KRUN-AUDIO]");
}

static void on_shutdown_signal(int sig) {
    (void)sig;
    int saved = errno;
    print_audio_stats_once();
    int fd = (int)g_shutdown_fd;
    if (fd >= 0) {
        uint64_t one = 1;
        ssize_t n = write(fd, &one, sizeof(one));
        (void)n;
    }
    errno = saved;
}

static void aq_output_cb(void *in_user_data, AudioQueueRef aq, AudioQueueBufferRef buf) {
    uc_audio_state_t *st = (uc_audio_state_t *)in_user_data;
    uint32_t cap = buf->mAudioDataBytesCapacity;
    uint8_t *dst = (uint8_t *)buf->mAudioData;
    size_t copied = 0;

    pthread_mutex_lock(&st->mu);
    if (st->stop) {
        pthread_mutex_unlock(&st->mu);
        return;
    }
    size_t n = st->avail < (size_t)cap ? st->avail : (size_t)cap;
    if (n > 0) {
        size_t first = UC_AUDIO_RING_BYTES - st->rpos;
        if (first > n) first = n;
        memcpy(dst, st->ring + st->rpos, first);
        if (n > first) {
            memcpy(dst + first, st->ring, n - first);
        }
        st->rpos = (st->rpos + n) % UC_AUDIO_RING_BYTES;
        st->avail -= n;
        copied = n;
    }
    pthread_mutex_unlock(&st->mu);

    if (copied < (size_t)cap) {
        memset(dst + copied, 0, (size_t)cap - copied);
    }
    buf->mAudioDataByteSize = cap;
    AudioQueueEnqueueBuffer(aq, buf, 0, NULL);
}

static void meter_audio_chunk(uc_audio_state_t *st, const uint8_t *buf, size_t len) {
    __atomic_add_fetch(&st->pcm_bytes, (uint64_t)len, __ATOMIC_RELAXED);
    size_t off = 0;
    uint64_t nz = 0;
    if (st->tail_len > 0) {
        size_t need = UC_AUDIO_FRAME_BYTES - st->tail_len;
        size_t take = len < need ? len : need;
        memcpy(st->tail + st->tail_len, buf, take);
        st->tail_len += take;
        off += take;
        if (st->tail_len == UC_AUDIO_FRAME_BYTES) {
            int16_t l = (int16_t)((uint16_t)st->tail[0] | ((uint16_t)st->tail[1] << 8));
            int16_t r = (int16_t)((uint16_t)st->tail[2] | ((uint16_t)st->tail[3] << 8));
            if (l != 0 || r != 0) nz++;
            st->tail_len = 0;
        }
    }
    while (off + UC_AUDIO_FRAME_BYTES <= len) {
        const uint8_t *f = buf + off;
        int16_t l = (int16_t)((uint16_t)f[0] | ((uint16_t)f[1] << 8));
        int16_t r = (int16_t)((uint16_t)f[2] | ((uint16_t)f[3] << 8));
        if (l != 0 || r != 0) nz++;
        off += UC_AUDIO_FRAME_BYTES;
    }
    if (off < len) {
        st->tail_len = len - off;
        memcpy(st->tail, buf + off, st->tail_len);
    }
    if (nz > 0) {
        __atomic_add_fetch(&st->nonzero_frames, nz, __ATOMIC_RELAXED);
    }
}

static void push_audio_ring(uc_audio_state_t *st, const uint8_t *buf, size_t len) {
    pthread_mutex_lock(&st->mu);
    if (len >= UC_AUDIO_RING_BYTES) {
        const uint8_t *tail = buf + (len - UC_AUDIO_RING_BYTES);
        memcpy(st->ring, tail, UC_AUDIO_RING_BYTES);
        st->rpos = 0;
        st->wpos = 0;
        st->avail = UC_AUDIO_RING_BYTES;
        pthread_mutex_unlock(&st->mu);
        return;
    }
    size_t free_bytes = UC_AUDIO_RING_BYTES - st->avail;
    if (len > free_bytes) {
        size_t drop = len - free_bytes;
        st->rpos = (st->rpos + drop) % UC_AUDIO_RING_BYTES;
        st->avail -= drop;
    }
    size_t first = UC_AUDIO_RING_BYTES - st->wpos;
    if (first > len) first = len;
    memcpy(st->ring + st->wpos, buf, first);
    if (len > first) {
        memcpy(st->ring, buf + first, len - first);
    }
    st->wpos = (st->wpos + len) % UC_AUDIO_RING_BYTES;
    st->avail += len;
    pthread_mutex_unlock(&st->mu);
}

static void *audio_bridge_thread(void *arg) {
    uc_audio_state_t *st = (uc_audio_state_t *)arg;
    AudioQueueRef aq = NULL;
    AudioQueueBufferRef bufs[UC_AUDIO_AQ_BUFS] = {NULL};

    if (!st->null_sink) {
        AudioStreamBasicDescription fmt = {0};
        fmt.mSampleRate = (Float64)UC_AUDIO_RATE;
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        fmt.mBytesPerPacket = UC_AUDIO_FRAME_BYTES;
        fmt.mFramesPerPacket = 1;
        fmt.mBytesPerFrame = UC_AUDIO_FRAME_BYTES;
        fmt.mChannelsPerFrame = UC_AUDIO_CHANNELS;
        fmt.mBitsPerChannel = 16;

        OSStatus os = AudioQueueNewOutput(&fmt, aq_output_cb, st, NULL, NULL, 0, &aq);
        if (os != noErr || !aq) {
            fprintf(stderr, "uc-krun: AudioQueueNewOutput failed (%d), falling back to null sink\n", (int)os);
            st->null_sink = true;
            aq = NULL;
        } else {
            for (int i = 0; i < UC_AUDIO_AQ_BUFS; i++) {
                if (AudioQueueAllocateBuffer(aq, UC_AUDIO_AQ_BUF_BYTES, &bufs[i]) != noErr) {
                    AudioQueueDispose(aq, true);
                    aq = NULL;
                    st->null_sink = true;
                    break;
                }
                memset(bufs[i]->mAudioData, 0, UC_AUDIO_AQ_BUF_BYTES);
                bufs[i]->mAudioDataByteSize = UC_AUDIO_AQ_BUF_BYTES;
                AudioQueueEnqueueBuffer(aq, bufs[i], 0, NULL);
            }
            if (aq && AudioQueueStart(aq, NULL) != noErr) {
                AudioQueueDispose(aq, true);
                aq = NULL;
                st->null_sink = true;
            }
        }
    }

    uint8_t buf[8192];
    bool live_logged = false;
    for (;;) {
        ssize_t n = read(st->fd, buf, sizeof(buf));
        if (n > 0) {
            meter_audio_chunk(st, buf, (size_t)n);
            if (!live_logged && __atomic_load_n(&st->nonzero_frames, __ATOMIC_RELAXED) > 0) {
                live_logged = true;
                write_audio_stats_fd(STDERR_FILENO, "[UC-KRUN-AUDIO-LIVE]");
            }
            if (!st->null_sink) {
                push_audio_ring(st, buf, (size_t)n);
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }

    pthread_mutex_lock(&st->mu);
    st->stop = true;
    pthread_mutex_unlock(&st->mu);

    if (aq) {
        AudioQueueStop(aq, true);
        AudioQueueDispose(aq, true);
    }
    print_audio_stats_once();
    return NULL;
}

static void die_neg(const char *what, int32_t rc) {
    if (rc < 0) {
        fprintf(stderr, "uc-krun: %s failed: rc=%d (%s)\n", what, rc, strerror(-rc));
        exit(1);
    }
}

static int parse_int(const char *s, const char *flag) {
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!s[0] || (end && *end) || v < -1 || v > 2147483647L) {
        fprintf(stderr, "uc-krun: invalid integer for %s: %s\n", flag, s);
        exit(2);
    }
    return (int)v;
}

static uint64_t parse_u64(const char *s, const char *flag) {
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (!s[0] || s[0] == '-' || (end && *end) || errno == ERANGE) {
        fprintf(stderr, "uc-krun: invalid unsigned integer for %s: %s\n", flag, s);
        exit(2);
    }
    return (uint64_t)v;
}

int main(int argc, char **argv) {
    const char *vmlinuz = NULL;
    const char *initrd = NULL;
    const char *disk = NULL;
    const char *root_uuid = NULL;
    uint8_t cpus = 4;
    uint32_t ram_mb = 4096;
    uint64_t shm_mb = 0;
    int net_fd = -1;
    int mux_fd = -1;
    int pkg_fd = -1;
    int print_fd = -1;
    bool audio = false;

    for (int i = 1; i < argc; i++) {
        const char *flag = argv[i];
        if (strcmp(flag, "--audio") == 0) {
            audio = true;
            continue;
        }
        if (i + 1 >= argc) {
            fprintf(stderr, "uc-krun: missing value for %s\n", flag);
            return 2;
        }
        const char *val = argv[++i];
        if (strcmp(flag, "--vmlinuz") == 0) vmlinuz = val;
        else if (strcmp(flag, "--initrd") == 0) initrd = val;
        else if (strcmp(flag, "--disk") == 0) disk = val;
        else if (strcmp(flag, "--root-uuid") == 0) root_uuid = val;
        else if (strcmp(flag, "--cpus") == 0) {
            uint64_t v = parse_u64(val, flag);
            if (v < 1u || v > 64u) {
                fprintf(stderr, "uc-krun: --cpus must be in 1..64 (got %llu)\n",
                        (unsigned long long)v);
                return 2;
            }
            cpus = (uint8_t)v;
        } else if (strcmp(flag, "--ram-mb") == 0) {
            uint64_t v = parse_u64(val, flag);
            if (v < 256u || v > 65536u) {
                fprintf(stderr, "uc-krun: --ram-mb must be in 256..65536 (got %llu)\n",
                        (unsigned long long)v);
                return 2;
            }
            ram_mb = (uint32_t)v;
        }
        else if (strcmp(flag, "--shm-mb") == 0) shm_mb = parse_u64(val, flag);
        else if (strcmp(flag, "--net-fd") == 0) net_fd = parse_int(val, flag);
        else if (strcmp(flag, "--mux-fd") == 0) mux_fd = parse_int(val, flag);
        else if (strcmp(flag, "--pkg-fd") == 0) pkg_fd = parse_int(val, flag);
        else if (strcmp(flag, "--print-fd") == 0) print_fd = parse_int(val, flag);
        else {
            fprintf(stderr, "uc-krun: unknown argument %s\n", flag);
            return 2;
        }
    }

    if (!vmlinuz || !initrd || !disk || !root_uuid) {
        fprintf(stderr, "uc-krun: --vmlinuz, --initrd, --disk, and --root-uuid are required\n");
        return 2;
    }

    krun_init_log(STDERR_FILENO, KRUN_LOG_LEVEL_WARN, KRUN_LOG_STYLE_NEVER, 0);

    int32_t ctx = krun_create_ctx();
    die_neg("krun_create_ctx", ctx);

    die_neg("krun_set_vm_config", krun_set_vm_config((uint32_t)ctx, cpus, ram_mb));
    die_neg("krun_disable_implicit_console", krun_disable_implicit_console((uint32_t)ctx));
    die_neg("krun_add_serial_console_default",
            krun_add_serial_console_default((uint32_t)ctx, STDIN_FILENO, STDOUT_FILENO));

    int audio_sv[2] = {-1, -1};
    pthread_t audio_tid;
    bool audio_bridge_started = false;
    bool use_krun_snd = (audio && krun_has_feature(KRUN_FEATURE_SND) == 1);
    if (audio && !use_krun_snd) {
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, audio_sv) == 0) {
            const char *null_env = getenv("UC_KRUN_AUDIO_NULL");
            g_audio.fd = audio_sv[0];
            g_audio.null_sink = (null_env && strcmp(null_env, "1") == 0);
            g_audio.active = true;
            atexit(print_audio_stats_once);
            if (pthread_create(&audio_tid, NULL, audio_bridge_thread, &g_audio) == 0) {
                audio_bridge_started = true;
            } else {
                close(audio_sv[0]);
                close(audio_sv[1]);
                audio_sv[0] = audio_sv[1] = -1;
                g_audio.active = false;
            }
        }
    }

    if (mux_fd >= 0 || pkg_fd >= 0 || print_fd >= 0 || audio_sv[1] >= 0) {
        int32_t con_id = krun_add_virtio_console_multiport((uint32_t)ctx);
        die_neg("krun_add_virtio_console_multiport", con_id);
        if (mux_fd >= 0) {
            int out_fd = dup(mux_fd);
            if (out_fd < 0) die_neg("dup(mux_fd)", -errno);
            die_neg("add uc.mux", krun_add_console_port_inout((uint32_t)ctx, (uint32_t)con_id, "uc.mux", mux_fd, out_fd));
        }
        if (pkg_fd >= 0) {
            int out_fd = dup(pkg_fd);
            if (out_fd < 0) die_neg("dup(pkg_fd)", -errno);
            die_neg("add uc.pkg", krun_add_console_port_inout((uint32_t)ctx, (uint32_t)con_id, "uc.pkg", pkg_fd, out_fd));
        }
        if (print_fd >= 0) {
            int out_fd = dup(print_fd);
            if (out_fd < 0) die_neg("dup(print_fd)", -errno);
            die_neg("add uc.print", krun_add_console_port_inout((uint32_t)ctx, (uint32_t)con_id, "uc.print", print_fd, out_fd));
        }
        if (audio_sv[1] >= 0) {
            int out_fd = dup(audio_sv[1]);
            if (out_fd < 0) die_neg("dup(uc.audio)", -errno);
            die_neg("add uc.audio",
                    krun_add_console_port_inout((uint32_t)ctx, (uint32_t)con_id, "uc.audio", audio_sv[1], out_fd));
        }
    }

    uint32_t fmt = KRUN_DISK_FORMAT_QCOW2;
    size_t dlen = strlen(disk);
    if (dlen > 4 && strcmp(disk + dlen - 4, ".raw") == 0) {
        fmt = KRUN_DISK_FORMAT_RAW;
    }
    die_neg("krun_add_disk3",
            krun_add_disk3((uint32_t)ctx, "root0", disk, fmt, false, false, KRUN_SYNC_RELAXED));

    char cmdline[1024];
    snprintf(cmdline, sizeof(cmdline), "root=UUID=%s rw console=ttyAMA0 rootwait quiet", root_uuid);
    die_neg("krun_set_kernel",
            krun_set_kernel((uint32_t)ctx, vmlinuz, KRUN_KERNEL_FORMAT_RAW, initrd, cmdline));

    if (shm_mb > 0) {
        if (krun_has_feature(KRUN_FEATURE_GPU) != 1) {
            fprintf(stderr, "uc-krun: libkrun built without GPU support\n");
            return 1;
        }
        die_neg("krun_set_gpu_options2",
                krun_set_gpu_options2((uint32_t)ctx, VIRGLRENDERER_VENUS | VIRGLRENDERER_NO_VIRGL,
                                     shm_mb * 1024ULL * 1024ULL));
    }

    if (use_krun_snd) {
        (void)krun_set_snd_device((uint32_t)ctx, true);
    }

    if (net_fd >= 0) {
        uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
        /* Pass features=0 because libkrun unixstream forwards raw Ethernet frames
         * without a virtio_net_hdr to uc-egress, so Linux must compute TCP/UDP checksums. */
        die_neg("krun_add_net_unixstream",
                krun_add_net_unixstream((uint32_t)ctx, NULL, net_fd, mac, 0, 0));
    } else {
        krun_disable_implicit_vsock((uint32_t)ctx);
    }

    int32_t shutdown_fd = krun_get_shutdown_eventfd((uint32_t)ctx);
    die_neg("krun_get_shutdown_eventfd", shutdown_fd);
    g_shutdown_fd = (sig_atomic_t)shutdown_fd;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_shutdown_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    int32_t rc = krun_start_enter((uint32_t)ctx);
    g_shutdown_fd = -1;
    close(shutdown_fd);
    if (audio_bridge_started) {
        shutdown(audio_sv[0], SHUT_RDWR);
        pthread_join(audio_tid, NULL);
        close(audio_sv[0]);
    }
    print_audio_stats_once();
    return rc;
}
