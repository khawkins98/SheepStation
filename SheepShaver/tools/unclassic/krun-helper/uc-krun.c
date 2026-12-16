/*
 * uc-krun: isolated Hypervisor.framework helper spawning Debian 13 via libkrun
 * with optional virtio-gpu Venus 3D acceleration, uc-egress netdev, and
 * multiport virtio-console channels (uc.mux, uc.pkg, uc.print).
 */
#include <errno.h>
#include <libkrun.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_shutdown_fd = -1;

static void on_shutdown_signal(int sig) {
    (void)sig;
    int saved = errno;
    int fd = (int)g_shutdown_fd;
    if (fd >= 0) {
        uint64_t one = 1;
        ssize_t n = write(fd, &one, sizeof(one));
        (void)n;
    }
    errno = saved;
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
    unsigned long long v = strtoull(s, &end, 10);
    if (!s[0] || (end && *end)) {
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

    for (int i = 1; i < argc; i++) {
        const char *flag = argv[i];
        if (i + 1 >= argc) {
            fprintf(stderr, "uc-krun: missing value for %s\n", flag);
            return 2;
        }
        const char *val = argv[++i];
        if (strcmp(flag, "--vmlinuz") == 0) vmlinuz = val;
        else if (strcmp(flag, "--initrd") == 0) initrd = val;
        else if (strcmp(flag, "--disk") == 0) disk = val;
        else if (strcmp(flag, "--root-uuid") == 0) root_uuid = val;
        else if (strcmp(flag, "--cpus") == 0) cpus = (uint8_t)parse_u64(val, flag);
        else if (strcmp(flag, "--ram-mb") == 0) ram_mb = (uint32_t)parse_u64(val, flag);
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

    if (mux_fd >= 0 || pkg_fd >= 0 || print_fd >= 0) {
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

    if (krun_has_feature(KRUN_FEATURE_SND) == 1) {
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
    return rc;
}
