/*
 * 64-bit Sensors HAL module (sensors.universal7570) for Samsung Galaxy J3 2017 (Exynos 7570).
 *
 * Drives kernel input/sysfs interfaces directly:
 *  - Accelerometer: STM K2HH (/dev/input "accelerometer_sensor", EV_REL REL_X/Y/Z,
 *    scale 9.80665 / 8192.0 m/s^2, sysfs /sys/class/sensors/accelerometer_sensor/{enable,poll_delay})
 *  - Proximity: Sensortek STK3013 or Sharp GP2AP070S (/dev/input "proximity_sensor",
 *    EV_ABS ABS_DISTANCE, distance * 8.0 cm, sysfs /sys/class/sensors/proximity_sensor/{enable,name})
 *
 * SPDX-License-Identifier: MIT
 */

#define LOG_TAG "sensors.universal7570"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include <hardware/hardware.h>
#include <hardware/sensors.h>
#include <log/log.h>

namespace {

constexpr int kHandleAccel = 0;
constexpr int kHandleProximity = 3;
constexpr float kAccelScale = 9.80665f / 8192.0f; /* K2HH 4G: 0.0011971008 */
constexpr float kProxMaxRangeCm = 8.0f;
constexpr int64_t kAccelMinDelayNs = 10000000LL;
constexpr int64_t kAccelMaxDelayNs = 200000000LL;

constexpr const char* kAccelEnablePath = "/sys/class/sensors/accelerometer_sensor/enable";
constexpr const char* kAccelDelayPath = "/sys/class/sensors/accelerometer_sensor/poll_delay";
constexpr const char* kProxEnablePath = "/sys/class/sensors/proximity_sensor/enable";
constexpr const char* kProxNamePath = "/sys/class/sensors/proximity_sensor/name";

int64_t nowBoottimeNs() {
    struct timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

int writeSysfsStr(const char* path, const char* value) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return -errno;
    }
    size_t len = strlen(value);
    ssize_t w = write(fd, value, len);
    int err = (w < 0) ? -errno : 0;
    close(fd);
    return err;
}

std::string readSysfsTrimmed(const char* path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    char buf[128]{};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return {};
    }
    std::string s(buf, static_cast<size_t>(n));
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    return s;
}

int openInputByName(const char* targetName) {
    DIR* dir = opendir("/dev/input");
    if (!dir) {
        return -1;
    }
    int foundFd = -1;
    struct dirent* de;
    while ((de = readdir(dir)) != nullptr) {
        if (strncmp(de->d_name, "event", 5) != 0) {
            continue;
        }
        char devPath[64];
        snprintf(devPath, sizeof(devPath), "/dev/input/%s", de->d_name);
        int fd = open(devPath, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        char name[128]{};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            strcmp(name, targetName) == 0) {
            foundFd = fd;
            break;
        }
        close(fd);
    }
    closedir(dir);
    return foundFd;
}

struct SensorsContext {
    sensors_poll_device_1_t device{};
    std::mutex lock;
    int wakeFd = -1;
    int accelFd = -1;
    int proxFd = -1;

    bool accelEnabled = false;
    bool proxEnabled = false;

    /* Pending axis assembly for evdev SYN_REPORT frames */
    bool accelDirty = false;
    float accelVec[3]{};
    int64_t accelHwTs = 0;

    bool proxDirty = false;
    float proxDist = kProxMaxRangeCm;

    std::deque<sensors_event_t> pendingQueue;

    static SensorsContext& from(sensors_poll_device_1_t* dev) {
        return *reinterpret_cast<SensorsContext*>(dev);
    }
    static SensorsContext& fromV0(sensors_poll_device_t* dev) {
        return *reinterpret_cast<SensorsContext*>(dev);
    }

    void signalWakeLocked() const {
        if (wakeFd >= 0) {
            uint64_t one = 1;
            ssize_t r = write(wakeFd, &one, sizeof(one));
            (void)r;
        }
    }

    void drainWakeLocked() const {
        if (wakeFd >= 0) {
            uint64_t val = 0;
            ssize_t r = read(wakeFd, &val, sizeof(val));
            (void)r;
        }
    }

    void drainInputFd(int fd) const {
        if (fd < 0) return;
        struct input_event ev[16];
        while (read(fd, ev, sizeof(ev)) > 0) {
        }
    }

    void queueProxInitialStateLocked() {
        if (proxFd < 0) return;
        struct input_absinfo absinfo{};
        if (ioctl(proxFd, EVIOCGABS(ABS_DISTANCE), &absinfo) == 0) {
            sensors_event_t ev{};
            ev.version = sizeof(sensors_event_t);
            ev.sensor = kHandleProximity;
            ev.type = SENSOR_TYPE_PROXIMITY;
            ev.timestamp = nowBoottimeNs();
            ev.distance = static_cast<float>(absinfo.value) * kProxMaxRangeCm;
            pendingQueue.push_back(ev);
            signalWakeLocked();
        }
    }
};

struct SensorCatalog {
    std::vector<sensor_t> list;
    std::string proxName;
    std::string proxVendor;
};

const SensorCatalog& getCatalog() {
    static SensorCatalog catalog = [] {
        SensorCatalog c;

        std::string pname = readSysfsTrimmed(kProxNamePath);
        if (pname.rfind("GP2A", 0) == 0) {
            c.proxName = "GP2AP070S Proximity";
            c.proxVendor = "SHARP";
        } else {
            c.proxName = "STK3013 Proximity";
            c.proxVendor = "SENSORTEK";
        }

        sensor_t accel{};
        accel.name = "K2HH Accelerometer";
        accel.vendor = "STM";
        accel.version = 1;
        accel.handle = kHandleAccel;
        accel.type = SENSOR_TYPE_ACCELEROMETER;
        accel.maxRange = 39.2266f;
        accel.resolution = kAccelScale;
        accel.power = 0.13f;
        accel.minDelay = 10000;
        accel.maxDelay = 200000;
        accel.stringType = SENSOR_STRING_TYPE_ACCELEROMETER;
        accel.requiredPermission = "";
        accel.flags = SENSOR_FLAG_CONTINUOUS_MODE;
        c.list.push_back(accel);

        sensor_t prox{};
        prox.name = c.proxName.c_str();
        prox.vendor = c.proxVendor.c_str();
        prox.version = 1;
        prox.handle = kHandleProximity;
        prox.type = SENSOR_TYPE_PROXIMITY;
        prox.maxRange = kProxMaxRangeCm;
        prox.resolution = kProxMaxRangeCm;
        prox.power = 0.75f;
        prox.minDelay = 0;
        prox.maxDelay = 200000;
        prox.stringType = SENSOR_STRING_TYPE_PROXIMITY;
        prox.requiredPermission = "";
        prox.flags = SENSOR_FLAG_WAKE_UP | SENSOR_FLAG_ON_CHANGE_MODE;
        c.list.push_back(prox);

        return c;
    }();
    return catalog;
}

int devActivate(struct sensors_poll_device_t* dev, int handle, int enabled) {
    auto& ctx = SensorsContext::fromV0(dev);
    std::lock_guard<std::mutex> guard(ctx.lock);
    const char* val = enabled ? "1" : "0";

    if (handle == kHandleAccel) {
        if (ctx.accelFd < 0) return -ENODEV;
        if (enabled) ctx.drainInputFd(ctx.accelFd);
        int r = writeSysfsStr(kAccelEnablePath, val);
        if (r == 0) {
            ctx.accelEnabled = (enabled != 0);
            ctx.accelDirty = false;
            ctx.accelHwTs = 0;
        }
        return r;
    }

    if (handle == kHandleProximity) {
        if (ctx.proxFd < 0) return -ENODEV;
        if (enabled) ctx.drainInputFd(ctx.proxFd);
        int r = writeSysfsStr(kProxEnablePath, val);
        if (r == 0) {
            ctx.proxEnabled = (enabled != 0);
            ctx.proxDirty = false;
            if (enabled) {
                ctx.queueProxInitialStateLocked();
            }
        }
        return r;
    }

    return -EINVAL;
}

int devSetDelay(struct sensors_poll_device_t* dev, int handle, int64_t periodNs) {
    auto& ctx = SensorsContext::fromV0(dev);
    std::lock_guard<std::mutex> guard(ctx.lock);

    if (handle == kHandleAccel) {
        if (ctx.accelFd < 0) return -ENODEV;
        int64_t clamped = std::max(kAccelMinDelayNs, std::min(kAccelMaxDelayNs, periodNs));
        char buf[32];
        snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(clamped));
        return writeSysfsStr(kAccelDelayPath, buf);
    }
    if (handle == kHandleProximity) {
        return (ctx.proxFd >= 0) ? 0 : -ENODEV;
    }
    return -EINVAL;
}

int devBatch(struct sensors_poll_device_1* dev, int handle, int /*flags*/,
             int64_t samplingPeriodNs, int64_t /*maxReportLatencyNs*/) {
    return devSetDelay(&dev->v0, handle, samplingPeriodNs);
}

int devFlush(struct sensors_poll_device_1* dev, int handle) {
    auto& ctx = SensorsContext::from(dev);
    std::lock_guard<std::mutex> guard(ctx.lock);

    bool active = (handle == kHandleAccel && ctx.accelEnabled) ||
                  (handle == kHandleProximity && ctx.proxEnabled);
    if (!active) {
        return -EINVAL;
    }

    sensors_event_t meta{};
    meta.version = META_DATA_VERSION;
    meta.sensor = 0;
    meta.type = SENSOR_TYPE_META_DATA;
    meta.timestamp = 0;
    meta.meta_data.what = META_DATA_FLUSH_COMPLETE;
    meta.meta_data.sensor = handle;
    ctx.pendingQueue.push_back(meta);
    ctx.signalWakeLocked();
    return 0;
}

void consumeAccelEventsLocked(SensorsContext& ctx) {
    struct input_event buf[32];
    ssize_t n;
    while ((n = read(ctx.accelFd, buf, sizeof(buf))) > 0) {
        size_t cnt = static_cast<size_t>(n) / sizeof(buf[0]);
        for (size_t i = 0; i < cnt; ++i) {
            const auto& ev = buf[i];
            if (ev.type == EV_REL) {
                switch (ev.code) {
                    case REL_X:
                        ctx.accelVec[0] = static_cast<float>(ev.value) * kAccelScale;
                        ctx.accelDirty = true;
                        break;
                    case REL_Y:
                        ctx.accelVec[1] = static_cast<float>(ev.value) * kAccelScale;
                        ctx.accelDirty = true;
                        break;
                    case REL_Z:
                        ctx.accelVec[2] = static_cast<float>(ev.value) * kAccelScale;
                        ctx.accelDirty = true;
                        break;
                    case REL_DIAL:
                        ctx.accelHwTs = static_cast<int64_t>(static_cast<uint64_t>(
                            static_cast<uint32_t>(ev.value)) << 32);
                        break;
                    case REL_MISC:
                        ctx.accelHwTs |= static_cast<uint32_t>(ev.value);
                        break;
                    default:
                        break;
                }
            } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                if (ctx.accelEnabled && ctx.accelDirty) {
                    sensors_event_t out{};
                    out.version = sizeof(sensors_event_t);
                    out.sensor = kHandleAccel;
                    out.type = SENSOR_TYPE_ACCELEROMETER;
                    out.timestamp = ctx.accelHwTs ? ctx.accelHwTs : nowBoottimeNs();
                    out.acceleration.x = ctx.accelVec[0];
                    out.acceleration.y = ctx.accelVec[1];
                    out.acceleration.z = ctx.accelVec[2];
                    out.acceleration.status = SENSOR_STATUS_ACCURACY_HIGH;
                    ctx.pendingQueue.push_back(out);
                }
                ctx.accelDirty = false;
                ctx.accelHwTs = 0;
            }
        }
    }
}

void consumeProxEventsLocked(SensorsContext& ctx) {
    struct input_event buf[16];
    ssize_t n;
    while ((n = read(ctx.proxFd, buf, sizeof(buf))) > 0) {
        size_t cnt = static_cast<size_t>(n) / sizeof(buf[0]);
        for (size_t i = 0; i < cnt; ++i) {
            const auto& ev = buf[i];
            if (ev.type == EV_ABS && ev.code == ABS_DISTANCE) {
                ctx.proxDist = static_cast<float>(ev.value) * kProxMaxRangeCm;
                ctx.proxDirty = true;
            } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                if (ctx.proxEnabled && ctx.proxDirty) {
                    sensors_event_t out{};
                    out.version = sizeof(sensors_event_t);
                    out.sensor = kHandleProximity;
                    out.type = SENSOR_TYPE_PROXIMITY;
                    out.timestamp = nowBoottimeNs();
                    out.distance = ctx.proxDist;
                    ctx.pendingQueue.push_back(out);
                }
                ctx.proxDirty = false;
            }
        }
    }
}

int devPoll(struct sensors_poll_device_t* dev, sensors_event_t* data, int count) {
    if (!dev || !data || count <= 0) {
        return -EINVAL;
    }
    auto& ctx = SensorsContext::fromV0(dev);

    while (true) {
        int wakeFd, accelFd, proxFd;
        {
            std::lock_guard<std::mutex> guard(ctx.lock);
            int emitted = 0;
            while (emitted < count && !ctx.pendingQueue.empty()) {
                data[emitted++] = ctx.pendingQueue.front();
                ctx.pendingQueue.pop_front();
            }
            if (emitted > 0) {
                return emitted;
            }
            wakeFd = ctx.wakeFd;
            accelFd = ctx.accelFd;
            proxFd = ctx.proxFd;
        }

        struct pollfd pfds[3]{};
        nfds_t nfds = 0;
        int wakeIdx = -1, accelIdx = -1, proxIdx = -1;
        if (wakeFd >= 0) {
            wakeIdx = static_cast<int>(nfds);
            pfds[nfds++] = {wakeFd, POLLIN, 0};
        }
        if (accelFd >= 0) {
            accelIdx = static_cast<int>(nfds);
            pfds[nfds++] = {accelFd, POLLIN, 0};
        }
        if (proxFd >= 0) {
            proxIdx = static_cast<int>(nfds);
            pfds[nfds++] = {proxFd, POLLIN, 0};
        }
        if (nfds == 0) {
            sleep(60);
            return -ENODEV;
        }

        int rc = poll(pfds, nfds, -1);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }

        std::lock_guard<std::mutex> guard(ctx.lock);
        if (wakeIdx >= 0 && (pfds[wakeIdx].revents & POLLIN)) {
            ctx.drainWakeLocked();
        }
        if (accelIdx >= 0 && (pfds[accelIdx].revents & POLLIN)) {
            consumeAccelEventsLocked(ctx);
        }
        if (proxIdx >= 0 && (pfds[proxIdx].revents & POLLIN)) {
            consumeProxEventsLocked(ctx);
        }
    }
}

int devClose(struct hw_device_t* dev) {
    auto* ctx = reinterpret_cast<SensorsContext*>(dev);
    if (!ctx) return 0;
    if (ctx->wakeFd >= 0) close(ctx->wakeFd);
    if (ctx->accelFd >= 0) close(ctx->accelFd);
    if (ctx->proxFd >= 0) close(ctx->proxFd);
    delete ctx;
    return 0;
}

int modGetSensorsList(struct sensors_module_t* /*module*/, struct sensor_t const** list) {
    const auto& cat = getCatalog();
    *list = cat.list.data();
    return static_cast<int>(cat.list.size());
}

int modSetOperationMode(unsigned int mode) {
    return (mode == 0) ? 0 : -EINVAL;
}

int modOpen(const struct hw_module_t* module, const char* id, struct hw_device_t** device) {
    if (!id || strcmp(id, SENSORS_HARDWARE_POLL) != 0 || !device) {
        return -EINVAL;
    }

    auto* ctx = new SensorsContext();
    ctx->wakeFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    ctx->accelFd = openInputByName("accelerometer_sensor");
    ctx->proxFd = openInputByName("proximity_sensor");

    if (ctx->accelFd < 0) ALOGW("accelerometer_sensor input device not found");
    if (ctx->proxFd < 0) ALOGW("proximity_sensor input device not found");

    ctx->device.common.tag = HARDWARE_DEVICE_TAG;
    ctx->device.common.version = SENSORS_DEVICE_API_VERSION_1_3;
    ctx->device.common.module = const_cast<hw_module_t*>(module);
    ctx->device.common.close = devClose;
    ctx->device.activate = devActivate;
    ctx->device.setDelay = devSetDelay;
    ctx->device.poll = devPoll;
    ctx->device.batch = devBatch;
    ctx->device.flush = devFlush;
    ctx->device.inject_sensor_data = nullptr;
    ctx->device.register_direct_channel = nullptr;
    ctx->device.config_direct_report = nullptr;

    *device = &ctx->device.common;
    ALOGI("Opened 64-bit sensors.universal7570 (accel=%d, prox=%d)", ctx->accelFd, ctx->proxFd);
    return 0;
}

struct hw_module_methods_t gModuleMethods = {
    .open = modOpen,
};

}  // namespace

__attribute__((visibility("default"))) struct sensors_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = SENSORS_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = SENSORS_HARDWARE_MODULE_ID,
        .name = "Universal7570 64-bit Sensors HAL",
        .author = "universal7570-arm64",
        .methods = &gModuleMethods,
        .dso = nullptr,
        .reserved = {},
    },
    .get_sensors_list = modGetSensorsList,
    .set_operation_mode = modSetOperationMode,
};
