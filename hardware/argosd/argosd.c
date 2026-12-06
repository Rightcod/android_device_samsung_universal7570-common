/*
 * Clean-room 64-bit argosd (Samsung Exynos network throughput PM QoS daemon).
 *
 * Reads /proc/device-tree/argos/boot_device@* net_boost,node entries, polls
 * /proc/net/dev every second, and pushes (mbps << 4) | (idx + 1) to
 * /dev/network_throughput matching kernel/drivers/staging/samsung/sec_argos.c.
 *
 * SPDX-License-Identifier: MIT
 */

#define LOG_TAG "argosd"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <android/log.h>

#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

#define ARGOS_DT_DIR "/proc/device-tree/argos"
#define MAX_ARGOS_DEVS 15 /* sec_argos TYPE_MASK_BIT is 0xF (1..15) */

struct argos_dev {
    char iface[32];
    uint64_t prev_bytes;
    int32_t last_mbps;
    int has_prev;
};

static int read_dt_iface(const char *path, char *out, size_t out_sz)
{
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    size_t n = fread(out, 1, out_sz - 1, fp);
    fclose(fp);
    if (n == 0) return -1;
    out[n] = '\0';
    for (size_t i = n; i > 0 && (out[i - 1] == '\n' || out[i - 1] == '\0' || out[i - 1] == ' '); i--) {
        out[i - 1] = '\0';
    }
    return out[0] ? 0 : -1;
}

static size_t discover_argos_devs(struct argos_dev *devs, size_t max_devs)
{
    DIR *dir = opendir(ARGOS_DT_DIR);
    if (!dir) return 0;

    size_t count = 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL && count < max_devs) {
        if (strncmp(de->d_name, "boot_device@", 12) != 0) continue;
        char prop[256];
        snprintf(prop, sizeof(prop), "%s/%s/net_boost,node", ARGOS_DT_DIR, de->d_name);
        if (read_dt_iface(prop, devs[count].iface, sizeof(devs[count].iface)) == 0) {
            devs[count].last_mbps = -1;
            ALOGI("monitoring argos node[%zu]: %s", count, devs[count].iface);
            count++;
        }
    }
    closedir(dir);
    return count;
}

static void sample_net_dev(struct argos_dev *devs, size_t count, int qos_fd)
{
    FILE *fp = fopen("/proc/net/dev", "r");
    if (!fp) return;

    char line[512];
    /* Skip 2 header lines */
    if (!fgets(line, sizeof(line), fp) || !fgets(line, sizeof(line), fp)) {
        fclose(fp);
        return;
    }

    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        char *colon = strchr(p, ':');
        if (!colon) continue;
        *colon = '\0';

        unsigned long long rx_bytes = 0, tx_bytes = 0;
        if (sscanf(colon + 1, " %llu %*s %*s %*s %*s %*s %*s %*s %llu",
                   &rx_bytes, &tx_bytes) != 2) {
            continue;
        }

        for (size_t i = 0; i < count; i++) {
            if (strcmp(p, devs[i].iface) != 0) continue;
            uint64_t total = rx_bytes + tx_bytes;
            int32_t mbps = 0;
            if (devs[i].has_prev && total >= devs[i].prev_bytes) {
                uint64_t delta = total - devs[i].prev_bytes;
                mbps = (int32_t)((delta * 8ULL) / 1000000ULL);
            }
            devs[i].prev_bytes = total;
            devs[i].has_prev = 1;

            if (mbps != devs[i].last_mbps) {
                int32_t encoded = (mbps << 4) | (int32_t)(i + 1);
                if (write(qos_fd, &encoded, sizeof(encoded)) == sizeof(encoded)) {
                    devs[i].last_mbps = mbps;
                }
            }
        }
    }
    fclose(fp);
}

int main(void)
{
    struct argos_dev devs[MAX_ARGOS_DEVS] = {0};
    size_t count = discover_argos_devs(devs, MAX_ARGOS_DEVS);
    int qos_fd = open("/dev/network_throughput", O_RDWR | O_CLOEXEC);

    if (count == 0 || qos_fd < 0) {
        ALOGW("argosd inactive (devs=%zu qos_fd=%d err=%s); idling",
              count, qos_fd, strerror(errno));
        if (qos_fd >= 0) close(qos_fd);
        for (;;) sleep(3600);
    }

    ALOGI("argosd 64-bit started (%zu interfaces)", count);
    for (;;) {
        sample_net_dev(devs, count, qos_fd);
        sleep(1);
    }
    return 0;
}
