/*
 * 64-bit HWC2 HAL module for Samsung Exynos 7570 DECON (/dev/graphics/fb0).
 *
 * Uses SurfaceFlinger's Panfrost/GLES client composition rendered into
 * ION-backed gralloc3 buffers and presents via DECON's S3CFB_WIN_CONFIG
 * ioctl with explicit acquire/retire sync fences and FBIO_WAITFORVSYNC.
 *
 * SPDX-License-Identifier: MIT
 */

#define LOG_TAG "hwcomposer.universal7570"

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <gralloc_exynos7570_priv.h>
#include <hardware/hardware.h>
#include <hardware/hwcomposer2.h>
#include <log/log.h>
#include <sync/sync.h>
#include <system/graphics.h>

namespace {

/* Kernel drivers/video/fbdev/exynos/decon_7570/decon.h (CONFIG_64BIT=y ABI) */
constexpr size_t kDeconMaxWin = 7;

enum decon_pixel_format : uint32_t {
    DECON_PIXEL_FORMAT_ARGB_8888 = 0,
    DECON_PIXEL_FORMAT_ABGR_8888 = 1,
    DECON_PIXEL_FORMAT_RGBA_8888 = 2,
    DECON_PIXEL_FORMAT_BGRA_8888 = 3,
    DECON_PIXEL_FORMAT_XRGB_8888 = 4,
    DECON_PIXEL_FORMAT_XBGR_8888 = 5,
    DECON_PIXEL_FORMAT_RGBX_8888 = 6,
    DECON_PIXEL_FORMAT_BGRX_8888 = 7,
    DECON_PIXEL_FORMAT_RGBA_5551 = 8,
    DECON_PIXEL_FORMAT_RGB_565 = 9,
};

enum decon_blending : uint32_t {
    DECON_BLENDING_NONE = 0,
    DECON_BLENDING_PREMULT = 1,
    DECON_BLENDING_COVERAGE = 2,
};

enum decon_idma_type : uint32_t {
    IDMA_G0 = 0,
};

struct decon_win_rect {
    int32_t x;
    int32_t y;
    uint32_t w;
    uint32_t h;
};

struct decon_frame {
    int32_t x;
    int32_t y;
    uint32_t w;
    uint32_t h;
    uint32_t f_w;
    uint32_t f_h;
};

struct vpp_params {
    uint64_t addr[3];
    uint32_t rot;
    uint32_t eq_mode;
};

struct decon_win_config {
    uint32_t state; /* 0 = DISABLED, 1 = COLOR, 2 = BUFFER, 3 = UPDATE */
    union {
        uint32_t color;
        struct {
            int32_t fd_idma[3];
            int32_t fence_fd;
            int32_t plane_alpha;
            uint32_t blending;
            uint32_t idma_type;
            uint32_t format;
            struct vpp_params vpp_parm;
            struct decon_win_rect block_area;
            struct decon_win_rect transparent_area;
            struct decon_win_rect opaque_area;
            struct decon_frame src;
        };
    };
    struct decon_frame dst;
    uint8_t protection;
};

struct decon_win_config_data {
    int32_t fence;
    int32_t fd_odma;
    struct decon_win_config config[kDeconMaxWin + 1];
};

static_assert(sizeof(decon_win_config) == 176, "decon_win_config ABI size mismatch");
static_assert(sizeof(decon_win_config_data) == 1416, "decon_win_config_data ABI size mismatch");

#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, uint32_t)
#endif
#define S3CFB_WIN_CONFIG _IOW('F', 209, struct decon_win_config_data)

constexpr hwc2_display_t kPrimaryDisplayId = 0;
constexpr hwc2_config_t kPrimaryConfigId = 0;

bool halFormatToDecon(int32_t halFmt, uint32_t* outDeconFmt) {
    switch (halFmt) {
        case HAL_PIXEL_FORMAT_RGBA_8888:
            *outDeconFmt = DECON_PIXEL_FORMAT_RGBA_8888;
            return true;
        case HAL_PIXEL_FORMAT_RGBX_8888:
            *outDeconFmt = DECON_PIXEL_FORMAT_RGBX_8888;
            return true;
        case HAL_PIXEL_FORMAT_BGRA_8888:
            *outDeconFmt = DECON_PIXEL_FORMAT_BGRA_8888;
            return true;
        case HAL_PIXEL_FORMAT_RGB_565:
            *outDeconFmt = DECON_PIXEL_FORMAT_RGB_565;
            return true;
        default:
            return false;
    }
}

struct LayerState {
    int32_t compositionType = HWC2_COMPOSITION_INVALID;
};

struct HwcContext {
    hwc2_device_t device{};
    int fbFd = -1;
    uint32_t width = 720;
    uint32_t height = 1280;
    int32_t vsyncPeriodNs = 16666667;
    int32_t dpiX = 294000;
    int32_t dpiY = 294000;

    std::mutex mutex;
    std::condition_variable vsyncCv;
    bool vsyncThreadStop = false;
    bool vsyncEnabled = false;
    bool hotplugPending = false;
    bool validated = false;
    int32_t powerMode = HWC2_POWER_MODE_ON;

    HWC2_PFN_HOTPLUG hotplugCb = nullptr;
    hwc2_callback_data_t hotplugData = nullptr;
    HWC2_PFN_VSYNC vsyncCb = nullptr;
    hwc2_callback_data_t vsyncData = nullptr;

    hwc2_layer_t nextLayerId = 1;
    std::unordered_map<hwc2_layer_t, LayerState> layers;

    buffer_handle_t clientTarget = nullptr;
    int32_t clientAcquireFence = -1;
    std::string dumpString;

    std::thread vsyncThread;

    static HwcContext& from(hwc2_device_t* dev) {
        return *reinterpret_cast<HwcContext*>(dev);
    }

    ~HwcContext() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            vsyncThreadStop = true;
        }
        vsyncCv.notify_all();
        if (vsyncThread.joinable()) {
            vsyncThread.join();
        }
        if (clientAcquireFence >= 0) {
            close(clientAcquireFence);
            clientAcquireFence = -1;
        }
        if (fbFd >= 0) {
            close(fbFd);
            fbFd = -1;
        }
    }

    void vsyncLoop() {
        while (true) {
            HWC2_PFN_VSYNC cb = nullptr;
            int fd = -1;
            {
                std::unique_lock<std::mutex> lock(mutex);
                vsyncCv.wait(lock, [this] {
                    return vsyncThreadStop ||
                           (vsyncEnabled && vsyncCb != nullptr &&
                            powerMode != HWC2_POWER_MODE_OFF);
                });
                if (vsyncThreadStop) {
                    return;
                }
                cb = vsyncCb;
                fd = fbFd;
            }

            uint32_t crtc = 0;
            if (ioctl(fd, FBIO_WAITFORVSYNC, &crtc) < 0) {
                usleep(static_cast<useconds_t>(vsyncPeriodNs / 1000));
            }

            struct timespec ts{};
            clock_gettime(CLOCK_MONOTONIC, &ts);
            int64_t timestamp = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;

            HWC2_PFN_VSYNC curCb = nullptr;
            hwc2_callback_data_t curData = nullptr;
            bool stillActive = false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                stillActive = !vsyncThreadStop && vsyncEnabled &&
                              vsyncCb == cb && powerMode != HWC2_POWER_MODE_OFF;
                curCb = vsyncCb;
                curData = vsyncData;
            }
            if (stillActive && curCb) {
                curCb(curData, kPrimaryDisplayId, timestamp);
            }
        }
    }
};

/* ---- HWC2 function hooks ------------------------------------------------ */

void dumpHook(hwc2_device_t* dev, uint32_t* outSize, char* outBuffer) {
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (!outBuffer) {
        char buf[256];
        snprintf(buf, sizeof(buf),
                 "Exynos7570 HWC2 (fb0 %ux%u, vsync=%dns, layers=%zu, power=%d)\n",
                 ctx.width, ctx.height, ctx.vsyncPeriodNs, ctx.layers.size(), ctx.powerMode);
        ctx.dumpString = buf;
        *outSize = static_cast<uint32_t>(ctx.dumpString.size());
    } else {
        *outSize = static_cast<uint32_t>(ctx.dumpString.copy(outBuffer, *outSize));
    }
}

int32_t registerCallbackHook(hwc2_device_t* dev, int32_t descriptor,
                             hwc2_callback_data_t callbackData, hwc2_function_pointer_t pointer) {
    auto& ctx = HwcContext::from(dev);
    switch (descriptor) {
        case HWC2_CALLBACK_HOTPLUG: {
            HWC2_PFN_HOTPLUG cb = reinterpret_cast<HWC2_PFN_HOTPLUG>(pointer);
            {
                std::lock_guard<std::mutex> lock(ctx.mutex);
                ctx.hotplugCb = cb;
                ctx.hotplugData = callbackData;
            }
            if (cb) {
                cb(callbackData, kPrimaryDisplayId, HWC2_CONNECTION_CONNECTED);
            }
            return HWC2_ERROR_NONE;
        }
        case HWC2_CALLBACK_REFRESH:
            return HWC2_ERROR_NONE;
        case HWC2_CALLBACK_VSYNC: {
            std::lock_guard<std::mutex> lock(ctx.mutex);
            ctx.vsyncCb = reinterpret_cast<HWC2_PFN_VSYNC>(pointer);
            ctx.vsyncData = callbackData;
            ctx.vsyncCv.notify_all();
            return HWC2_ERROR_NONE;
        }
        default:
            return HWC2_ERROR_BAD_PARAMETER;
    }
}

uint32_t getMaxVirtualDisplayCountHook(hwc2_device_t* /*dev*/) {
    return 0;
}

int32_t createVirtualDisplayHook(hwc2_device_t* /*dev*/, uint32_t /*w*/, uint32_t /*h*/,
                                 int32_t* /*fmt*/, hwc2_display_t* /*out*/) {
    return HWC2_ERROR_NO_RESOURCES;
}

int32_t destroyVirtualDisplayHook(hwc2_device_t* /*dev*/, hwc2_display_t /*display*/) {
    return HWC2_ERROR_BAD_DISPLAY;
}

int32_t setOutputBufferHook(hwc2_device_t* /*dev*/, hwc2_display_t /*display*/,
                            buffer_handle_t /*buf*/, int32_t /*releaseFence*/) {
    return HWC2_ERROR_BAD_DISPLAY;
}

int32_t getDisplayNameHook(hwc2_device_t* /*dev*/, hwc2_display_t display, uint32_t* outSize,
                           char* outName) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    static constexpr const char kName[] = "Exynos7570 DECON";
    if (!outName) {
        *outSize = static_cast<uint32_t>(sizeof(kName) - 1);
    } else {
        uint32_t n = *outSize < sizeof(kName) - 1 ? *outSize : static_cast<uint32_t>(sizeof(kName) - 1);
        memcpy(outName, kName, n);
        *outSize = n;
    }
    return HWC2_ERROR_NONE;
}

int32_t getDisplayTypeHook(hwc2_device_t* /*dev*/, hwc2_display_t display, int32_t* outType) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    *outType = HWC2_DISPLAY_TYPE_PHYSICAL;
    return HWC2_ERROR_NONE;
}

int32_t getDozeSupportHook(hwc2_device_t* /*dev*/, hwc2_display_t display, int32_t* outSupport) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    *outSupport = 0;
    return HWC2_ERROR_NONE;
}

int32_t getHdrCapabilitiesHook(hwc2_device_t* /*dev*/, hwc2_display_t display, uint32_t* outNumTypes,
                               int32_t* /*outTypes*/, float* outMaxLum, float* outMaxAvgLum,
                               float* outMinLum) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    *outNumTypes = 0;
    if (outMaxLum) *outMaxLum = -1.0f;
    if (outMaxAvgLum) *outMaxAvgLum = -1.0f;
    if (outMinLum) *outMinLum = -1.0f;
    return HWC2_ERROR_NONE;
}

int32_t setPowerModeHook(hwc2_device_t* dev, hwc2_display_t display, int32_t mode) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    int blankCmd;
    switch (mode) {
        case HWC2_POWER_MODE_OFF:
            blankCmd = FB_BLANK_POWERDOWN;
            break;
        case HWC2_POWER_MODE_ON:
            blankCmd = FB_BLANK_UNBLANK;
            break;
        case HWC2_POWER_MODE_DOZE:
        case HWC2_POWER_MODE_DOZE_SUSPEND:
            return HWC2_ERROR_UNSUPPORTED;
        default:
            return HWC2_ERROR_BAD_PARAMETER;
    }

    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (ctx.powerMode != mode) {
        if (ioctl(ctx.fbFd, FBIOBLANK, blankCmd) < 0) {
            ALOGE("FBIOBLANK(%d) failed: %s", blankCmd, strerror(errno));
            return HWC2_ERROR_UNSUPPORTED;
        }
        ctx.powerMode = mode;
        ctx.vsyncCv.notify_all();
    }
    return HWC2_ERROR_NONE;
}

int32_t setVsyncEnabledHook(hwc2_device_t* dev, hwc2_display_t display, int32_t enabled) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    if (enabled != HWC2_VSYNC_ENABLE && enabled != HWC2_VSYNC_DISABLE) {
        return HWC2_ERROR_BAD_PARAMETER;
    }
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    ctx.vsyncEnabled = (enabled == HWC2_VSYNC_ENABLE);
    ctx.vsyncCv.notify_all();
    return HWC2_ERROR_NONE;
}

int32_t getColorModesHook(hwc2_device_t* /*dev*/, hwc2_display_t display, uint32_t* outNumModes,
                          int32_t* outModes) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    if (!outModes) {
        *outNumModes = 1;
    } else if (*outNumModes > 0) {
        outModes[0] = HAL_COLOR_MODE_NATIVE;
        *outNumModes = 1;
    }
    return HWC2_ERROR_NONE;
}

int32_t setColorModeHook(hwc2_device_t* /*dev*/, hwc2_display_t display, int32_t mode) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    if (mode != HAL_COLOR_MODE_NATIVE) return HWC2_ERROR_UNSUPPORTED;
    return HWC2_ERROR_NONE;
}

int32_t setColorTransformHook(hwc2_device_t* /*dev*/, hwc2_display_t display,
                              const float* /*matrix*/, int32_t hint) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    return (hint == HAL_COLOR_TRANSFORM_IDENTITY) ? HWC2_ERROR_NONE : HWC2_ERROR_UNSUPPORTED;
}

int32_t getClientTargetSupportHook(hwc2_device_t* dev, hwc2_display_t display, uint32_t width,
                                   uint32_t height, int32_t format, int32_t dataspace) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    (void)dataspace;
    auto& ctx = HwcContext::from(dev);
    uint32_t dummy;
    return (width == ctx.width && height == ctx.height && halFormatToDecon(format, &dummy))
               ? HWC2_ERROR_NONE
               : HWC2_ERROR_UNSUPPORTED;
}

int32_t setClientTargetHook(hwc2_device_t* dev, hwc2_display_t display, buffer_handle_t target,
                            int32_t acquireFence, int32_t /*dataspace*/, hwc_region_t /*damage*/) {
    if (display != kPrimaryDisplayId) {
        if (acquireFence >= 0) close(acquireFence);
        return HWC2_ERROR_BAD_DISPLAY;
    }
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (ctx.clientAcquireFence >= 0) {
        close(ctx.clientAcquireFence);
    }
    ctx.clientTarget = target;
    ctx.clientAcquireFence = acquireFence;
    return HWC2_ERROR_NONE;
}

int32_t getDisplayConfigsHook(hwc2_device_t* /*dev*/, hwc2_display_t display,
                              uint32_t* outNumConfigs, hwc2_config_t* outConfigs) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    if (!outConfigs) {
        *outNumConfigs = 1;
    } else if (*outNumConfigs > 0) {
        outConfigs[0] = kPrimaryConfigId;
        *outNumConfigs = 1;
    }
    return HWC2_ERROR_NONE;
}

int32_t getDisplayAttributeHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_config_t config,
                                int32_t attribute, int32_t* outValue) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    if (config != kPrimaryConfigId) return HWC2_ERROR_BAD_CONFIG;
    auto& ctx = HwcContext::from(dev);
    switch (attribute) {
        case HWC2_ATTRIBUTE_WIDTH:
            *outValue = static_cast<int32_t>(ctx.width);
            return HWC2_ERROR_NONE;
        case HWC2_ATTRIBUTE_HEIGHT:
            *outValue = static_cast<int32_t>(ctx.height);
            return HWC2_ERROR_NONE;
        case HWC2_ATTRIBUTE_VSYNC_PERIOD:
            *outValue = ctx.vsyncPeriodNs;
            return HWC2_ERROR_NONE;
        case HWC2_ATTRIBUTE_DPI_X:
            *outValue = ctx.dpiX;
            return HWC2_ERROR_NONE;
        case HWC2_ATTRIBUTE_DPI_Y:
            *outValue = ctx.dpiY;
            return HWC2_ERROR_NONE;
        case HWC2_ATTRIBUTE_CONFIG_GROUP:
            *outValue = 0;
            return HWC2_ERROR_NONE;
        default:
            return HWC2_ERROR_BAD_PARAMETER;
    }
}

int32_t getActiveConfigHook(hwc2_device_t* /*dev*/, hwc2_display_t display,
                            hwc2_config_t* outConfig) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    *outConfig = kPrimaryConfigId;
    return HWC2_ERROR_NONE;
}

int32_t setActiveConfigHook(hwc2_device_t* /*dev*/, hwc2_display_t display, hwc2_config_t config) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    return (config == kPrimaryConfigId) ? HWC2_ERROR_NONE : HWC2_ERROR_BAD_CONFIG;
}

int32_t validateDisplayHook(hwc2_device_t* dev, hwc2_display_t display,
                            uint32_t* outNumTypes, uint32_t* outNumRequests) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    uint32_t changed = 0;
    for (const auto& kv : ctx.layers) {
        if (kv.second.compositionType != HWC2_COMPOSITION_CLIENT) {
            ++changed;
        }
    }
    *outNumTypes = changed;
    *outNumRequests = 0;
    ctx.validated = true;
    return changed ? HWC2_ERROR_HAS_CHANGES : HWC2_ERROR_NONE;
}

int32_t getChangedCompositionTypesHook(hwc2_device_t* dev, hwc2_display_t display,
                                       uint32_t* outNumElements, hwc2_layer_t* outLayers,
                                       int32_t* outTypes) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (!ctx.validated) return HWC2_ERROR_NOT_VALIDATED;

    uint32_t count = 0;
    uint32_t maxCount = (outLayers && outTypes) ? *outNumElements : UINT32_MAX;
    for (const auto& kv : ctx.layers) {
        if (kv.second.compositionType != HWC2_COMPOSITION_CLIENT) {
            if (outLayers && outTypes) {
                if (count >= maxCount) break;
                outLayers[count] = kv.first;
                outTypes[count] = HWC2_COMPOSITION_CLIENT;
            }
            ++count;
        }
    }
    *outNumElements = count;
    return HWC2_ERROR_NONE;
}

int32_t getDisplayRequestsHook(hwc2_device_t* dev, hwc2_display_t display,
                               int32_t* outDisplayRequests, uint32_t* outNumElements,
                               hwc2_layer_t* /*outLayers*/, int32_t* /*outLayerRequests*/) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (!ctx.validated) return HWC2_ERROR_NOT_VALIDATED;
    *outDisplayRequests = 0;
    *outNumElements = 0;
    return HWC2_ERROR_NONE;
}

int32_t acceptDisplayChangesHook(hwc2_device_t* dev, hwc2_display_t display) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (!ctx.validated) return HWC2_ERROR_NOT_VALIDATED;
    for (auto& kv : ctx.layers) {
        kv.second.compositionType = HWC2_COMPOSITION_CLIENT;
    }
    return HWC2_ERROR_NONE;
}

int32_t presentDisplayHook(hwc2_device_t* dev, hwc2_display_t display, int32_t* outPresentFence) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (!ctx.validated) return HWC2_ERROR_NOT_VALIDATED;
    *outPresentFence = -1;

    int32_t acquireFence = ctx.clientAcquireFence;
    ctx.clientAcquireFence = -1;

    if (ctx.powerMode == HWC2_POWER_MODE_OFF || !ctx.clientTarget) {
        if (acquireFence >= 0) close(acquireFence);
        return HWC2_ERROR_NONE;
    }

    struct exynos7570_priv_handle* priv = exynos7570_priv(ctx.clientTarget);
    uint32_t deconFmt = DECON_PIXEL_FORMAT_RGBA_8888;
    if (!priv || !halFormatToDecon(static_cast<int32_t>(priv->alloc_format & 0xffffffffU), &deconFmt)) {
        if (acquireFence >= 0) {
            sync_wait(acquireFence, 1000);
            close(acquireFence);
        }
        ALOGE("presentDisplay: invalid client target handle=%p", ctx.clientTarget);
        return HWC2_ERROR_BAD_PARAMETER;
    }

    struct decon_win_config_data winData{};
    winData.fence = -1;
    winData.fd_odma = -1;
    for (size_t i = 0; i <= kDeconMaxWin; ++i) {
        winData.config[i].fd_idma[0] = -1;
        winData.config[i].fd_idma[1] = -1;
        winData.config[i].fd_idma[2] = -1;
        winData.config[i].fence_fd = -1;
    }

    auto& w0 = winData.config[0];
    w0.state = 2; /* DECON_WIN_STATE_BUFFER */
    w0.fd_idma[0] = priv->fds[0];
    w0.fence_fd = acquireFence;
    w0.plane_alpha = 255;
    w0.blending = DECON_BLENDING_NONE; /* DECON requires NONE on window 0 */
    w0.idma_type = IDMA_G0;
    w0.format = deconFmt;
    w0.vpp_parm.rot = 0;
    w0.vpp_parm.eq_mode = 0;

    uint32_t srcStride = priv->stride ? priv->stride : ctx.width;
    uint32_t srcAllocH = priv->plane_info[0].alloc_height
                             ? priv->plane_info[0].alloc_height
                             : static_cast<uint32_t>(priv->height);
    if (srcAllocH < ctx.height) srcAllocH = ctx.height;

    w0.src = {0, 0, ctx.width, ctx.height, srcStride, srcAllocH};
    w0.dst = {0, 0, ctx.width, ctx.height, ctx.width, ctx.height};

    int ret = ioctl(ctx.fbFd, S3CFB_WIN_CONFIG, &winData);
    if (acquireFence >= 0) {
        if (ret < 0) sync_wait(acquireFence, 1000);
        close(acquireFence);
    }

    if (ret < 0) {
        ALOGE("S3CFB_WIN_CONFIG failed: %s", strerror(errno));
        return HWC2_ERROR_NO_RESOURCES;
    }

    *outPresentFence = winData.fence;
    return HWC2_ERROR_NONE;
}

int32_t getReleaseFencesHook(hwc2_device_t* /*dev*/, hwc2_display_t display,
                             uint32_t* outNumElements, hwc2_layer_t* /*outLayers*/,
                             int32_t* /*outFences*/) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    *outNumElements = 0;
    return HWC2_ERROR_NONE;
}

int32_t createLayerHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_layer_t* outLayer) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    hwc2_layer_t id = ctx.nextLayerId++;
    ctx.layers.emplace(id, LayerState{});
    ctx.validated = false;
    *outLayer = id;
    return HWC2_ERROR_NONE;
}

int32_t destroyLayerHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_layer_t layer) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (ctx.layers.erase(layer) == 0) return HWC2_ERROR_BAD_LAYER;
    ctx.validated = false;
    return HWC2_ERROR_NONE;
}

int32_t setLayerCompositionTypeHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_layer_t layer,
                                    int32_t type) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    auto it = ctx.layers.find(layer);
    if (it == ctx.layers.end()) return HWC2_ERROR_BAD_LAYER;
    it->second.compositionType = type;
    ctx.validated = false;
    return HWC2_ERROR_NONE;
}

int32_t setCursorPositionHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_layer_t layer,
                              int32_t /*x*/, int32_t /*y*/) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    return ctx.layers.count(layer) ? HWC2_ERROR_NONE : HWC2_ERROR_BAD_LAYER;
}

int32_t setLayerBufferHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_layer_t layer,
                           buffer_handle_t /*buffer*/, int32_t acquireFence) {
    if (acquireFence >= 0) close(acquireFence);
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    return ctx.layers.count(layer) ? HWC2_ERROR_NONE : HWC2_ERROR_BAD_LAYER;
}

template <typename T>
int32_t setLayerStateHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_layer_t layer, T /*val*/) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    if (!ctx.layers.count(layer)) return HWC2_ERROR_BAD_LAYER;
    ctx.validated = false;
    return HWC2_ERROR_NONE;
}

int32_t setLayerSurfaceDamageHook(hwc2_device_t* dev, hwc2_display_t display, hwc2_layer_t layer,
                                  hwc_region_t /*damage*/) {
    if (display != kPrimaryDisplayId) return HWC2_ERROR_BAD_DISPLAY;
    auto& ctx = HwcContext::from(dev);
    std::lock_guard<std::mutex> lock(ctx.mutex);
    return ctx.layers.count(layer) ? HWC2_ERROR_NONE : HWC2_ERROR_BAD_LAYER;
}

template <typename PFN, typename T>
hwc2_function_pointer_t asFP(T fn) {
    static_assert(std::is_same<PFN, T>::value, "HWC2 function pointer signature mismatch");
    return reinterpret_cast<hwc2_function_pointer_t>(fn);
}

hwc2_function_pointer_t getFunctionHook(hwc2_device_t* /*dev*/, int32_t descriptor) {
    switch (descriptor) {
        case HWC2_FUNCTION_DUMP:
            return asFP<HWC2_PFN_DUMP>(dumpHook);
        case HWC2_FUNCTION_REGISTER_CALLBACK:
            return asFP<HWC2_PFN_REGISTER_CALLBACK>(registerCallbackHook);
        case HWC2_FUNCTION_GET_MAX_VIRTUAL_DISPLAY_COUNT:
            return asFP<HWC2_PFN_GET_MAX_VIRTUAL_DISPLAY_COUNT>(getMaxVirtualDisplayCountHook);
        case HWC2_FUNCTION_CREATE_VIRTUAL_DISPLAY:
            return asFP<HWC2_PFN_CREATE_VIRTUAL_DISPLAY>(createVirtualDisplayHook);
        case HWC2_FUNCTION_DESTROY_VIRTUAL_DISPLAY:
            return asFP<HWC2_PFN_DESTROY_VIRTUAL_DISPLAY>(destroyVirtualDisplayHook);
        case HWC2_FUNCTION_SET_OUTPUT_BUFFER:
            return asFP<HWC2_PFN_SET_OUTPUT_BUFFER>(setOutputBufferHook);
        case HWC2_FUNCTION_GET_DISPLAY_NAME:
            return asFP<HWC2_PFN_GET_DISPLAY_NAME>(getDisplayNameHook);
        case HWC2_FUNCTION_GET_DISPLAY_TYPE:
            return asFP<HWC2_PFN_GET_DISPLAY_TYPE>(getDisplayTypeHook);
        case HWC2_FUNCTION_GET_DOZE_SUPPORT:
            return asFP<HWC2_PFN_GET_DOZE_SUPPORT>(getDozeSupportHook);
        case HWC2_FUNCTION_GET_HDR_CAPABILITIES:
            return asFP<HWC2_PFN_GET_HDR_CAPABILITIES>(getHdrCapabilitiesHook);
        case HWC2_FUNCTION_SET_POWER_MODE:
            return asFP<HWC2_PFN_SET_POWER_MODE>(setPowerModeHook);
        case HWC2_FUNCTION_SET_VSYNC_ENABLED:
            return asFP<HWC2_PFN_SET_VSYNC_ENABLED>(setVsyncEnabledHook);
        case HWC2_FUNCTION_GET_COLOR_MODES:
            return asFP<HWC2_PFN_GET_COLOR_MODES>(getColorModesHook);
        case HWC2_FUNCTION_SET_COLOR_MODE:
            return asFP<HWC2_PFN_SET_COLOR_MODE>(setColorModeHook);
        case HWC2_FUNCTION_SET_COLOR_TRANSFORM:
            return asFP<HWC2_PFN_SET_COLOR_TRANSFORM>(setColorTransformHook);
        case HWC2_FUNCTION_GET_CLIENT_TARGET_SUPPORT:
            return asFP<HWC2_PFN_GET_CLIENT_TARGET_SUPPORT>(getClientTargetSupportHook);
        case HWC2_FUNCTION_SET_CLIENT_TARGET:
            return asFP<HWC2_PFN_SET_CLIENT_TARGET>(setClientTargetHook);
        case HWC2_FUNCTION_GET_DISPLAY_CONFIGS:
            return asFP<HWC2_PFN_GET_DISPLAY_CONFIGS>(getDisplayConfigsHook);
        case HWC2_FUNCTION_GET_DISPLAY_ATTRIBUTE:
            return asFP<HWC2_PFN_GET_DISPLAY_ATTRIBUTE>(getDisplayAttributeHook);
        case HWC2_FUNCTION_GET_ACTIVE_CONFIG:
            return asFP<HWC2_PFN_GET_ACTIVE_CONFIG>(getActiveConfigHook);
        case HWC2_FUNCTION_SET_ACTIVE_CONFIG:
            return asFP<HWC2_PFN_SET_ACTIVE_CONFIG>(setActiveConfigHook);
        case HWC2_FUNCTION_VALIDATE_DISPLAY:
            return asFP<HWC2_PFN_VALIDATE_DISPLAY>(validateDisplayHook);
        case HWC2_FUNCTION_GET_CHANGED_COMPOSITION_TYPES:
            return asFP<HWC2_PFN_GET_CHANGED_COMPOSITION_TYPES>(getChangedCompositionTypesHook);
        case HWC2_FUNCTION_GET_DISPLAY_REQUESTS:
            return asFP<HWC2_PFN_GET_DISPLAY_REQUESTS>(getDisplayRequestsHook);
        case HWC2_FUNCTION_ACCEPT_DISPLAY_CHANGES:
            return asFP<HWC2_PFN_ACCEPT_DISPLAY_CHANGES>(acceptDisplayChangesHook);
        case HWC2_FUNCTION_PRESENT_DISPLAY:
            return asFP<HWC2_PFN_PRESENT_DISPLAY>(presentDisplayHook);
        case HWC2_FUNCTION_GET_RELEASE_FENCES:
            return asFP<HWC2_PFN_GET_RELEASE_FENCES>(getReleaseFencesHook);
        case HWC2_FUNCTION_CREATE_LAYER:
            return asFP<HWC2_PFN_CREATE_LAYER>(createLayerHook);
        case HWC2_FUNCTION_DESTROY_LAYER:
            return asFP<HWC2_PFN_DESTROY_LAYER>(destroyLayerHook);
        case HWC2_FUNCTION_SET_CURSOR_POSITION:
            return asFP<HWC2_PFN_SET_CURSOR_POSITION>(setCursorPositionHook);
        case HWC2_FUNCTION_SET_LAYER_BUFFER:
            return asFP<HWC2_PFN_SET_LAYER_BUFFER>(setLayerBufferHook);
        case HWC2_FUNCTION_SET_LAYER_SURFACE_DAMAGE:
            return asFP<HWC2_PFN_SET_LAYER_SURFACE_DAMAGE>(setLayerSurfaceDamageHook);
        case HWC2_FUNCTION_SET_LAYER_COMPOSITION_TYPE:
            return asFP<HWC2_PFN_SET_LAYER_COMPOSITION_TYPE>(setLayerCompositionTypeHook);
        case HWC2_FUNCTION_SET_LAYER_BLEND_MODE:
            return asFP<HWC2_PFN_SET_LAYER_BLEND_MODE>(setLayerStateHook<int32_t>);
        case HWC2_FUNCTION_SET_LAYER_COLOR:
            return asFP<HWC2_PFN_SET_LAYER_COLOR>(setLayerStateHook<hwc_color_t>);
        case HWC2_FUNCTION_SET_LAYER_DATASPACE:
            return asFP<HWC2_PFN_SET_LAYER_DATASPACE>(setLayerStateHook<int32_t>);
        case HWC2_FUNCTION_SET_LAYER_DISPLAY_FRAME:
            return asFP<HWC2_PFN_SET_LAYER_DISPLAY_FRAME>(setLayerStateHook<hwc_rect_t>);
        case HWC2_FUNCTION_SET_LAYER_PLANE_ALPHA:
            return asFP<HWC2_PFN_SET_LAYER_PLANE_ALPHA>(setLayerStateHook<float>);
        case HWC2_FUNCTION_SET_LAYER_SIDEBAND_STREAM:
            return asFP<HWC2_PFN_SET_LAYER_SIDEBAND_STREAM>(setLayerStateHook<const native_handle_t*>);
        case HWC2_FUNCTION_SET_LAYER_SOURCE_CROP:
            return asFP<HWC2_PFN_SET_LAYER_SOURCE_CROP>(setLayerStateHook<hwc_frect_t>);
        case HWC2_FUNCTION_SET_LAYER_TRANSFORM:
            return asFP<HWC2_PFN_SET_LAYER_TRANSFORM>(setLayerStateHook<int32_t>);
        case HWC2_FUNCTION_SET_LAYER_VISIBLE_REGION:
            return asFP<HWC2_PFN_SET_LAYER_VISIBLE_REGION>(setLayerStateHook<hwc_region_t>);
        case HWC2_FUNCTION_SET_LAYER_Z_ORDER:
            return asFP<HWC2_PFN_SET_LAYER_Z_ORDER>(setLayerStateHook<uint32_t>);
        default:
            return nullptr;
    }
}

void getCapabilitiesHook(hwc2_device_t* /*dev*/, uint32_t* outCount, int32_t* /*outCaps*/) {
    *outCount = 0;
}

int closeHook(hw_device_t* dev) {
    delete reinterpret_cast<HwcContext*>(dev);
    return 0;
}

int openHook(const hw_module_t* module, const char* id, hw_device_t** outDev) {
    if (!id || strcmp(id, HWC_HARDWARE_COMPOSER) != 0 || !outDev) {
        return -EINVAL;
    }

    int fbFd = open("/dev/graphics/fb0", O_RDWR | O_CLOEXEC);
    if (fbFd < 0) {
        ALOGE("open(/dev/graphics/fb0) failed: %s", strerror(errno));
        return -errno;
    }

    struct fb_var_screeninfo vinfo{};
    if (ioctl(fbFd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
        ALOGE("FBIOGET_VSCREENINFO failed: %s", strerror(errno));
        close(fbFd);
        return -errno;
    }

    if (ioctl(fbFd, FBIOBLANK, FB_BLANK_UNBLANK) < 0) {
        ALOGW("FB_BLANK_UNBLANK failed: %s", strerror(errno));
    }

    auto* ctx = new HwcContext();
    ctx->fbFd = fbFd;
    ctx->width = vinfo.xres > 0 ? vinfo.xres : 720;
    ctx->height = vinfo.yres > 0 ? vinfo.yres : 1280;

    uint64_t totalH = ctx->width + vinfo.left_margin + vinfo.right_margin + vinfo.hsync_len;
    uint64_t totalV = ctx->height + vinfo.upper_margin + vinfo.lower_margin + vinfo.vsync_len;
    if (vinfo.pixclock > 0 && totalH > 0 && totalV > 0) {
        uint64_t ns = (totalH * totalV * static_cast<uint64_t>(vinfo.pixclock)) / 1000ULL;
        if (ns >= 8333333ULL && ns <= 33333333ULL) {
            ctx->vsyncPeriodNs = static_cast<int32_t>(ns);
        }
    }
    if (vinfo.width > 0 && vinfo.width < 1000) {
        ctx->dpiX = static_cast<int32_t>((static_cast<uint64_t>(ctx->width) * 25400ULL) / vinfo.width);
    }
    if (vinfo.height > 0 && vinfo.height < 1000) {
        ctx->dpiY = static_cast<int32_t>((static_cast<uint64_t>(ctx->height) * 25400ULL) / vinfo.height);
    }

    ctx->device.common.tag = HARDWARE_DEVICE_TAG;
    ctx->device.common.version = HWC_DEVICE_API_VERSION_2_0;
    ctx->device.common.module = const_cast<hw_module_t*>(module);
    ctx->device.common.close = closeHook;
    ctx->device.getCapabilities = getCapabilitiesHook;
    ctx->device.getFunction = getFunctionHook;

    ctx->vsyncThread = std::thread(&HwcContext::vsyncLoop, ctx);

    *outDev = &ctx->device.common;
    ALOGI("Opened 64-bit Exynos7570 DECON HWC2 (%ux%u, vsync=%dns)",
          ctx->width, ctx->height, ctx->vsyncPeriodNs);
    return 0;
}

hw_module_methods_t gModuleMethods = {
    .open = openHook,
};

}  // namespace

__attribute__((visibility("default"))) hw_module_t HAL_MODULE_INFO_SYM = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = HWC_MODULE_API_VERSION_0_1,
    .hal_api_version = HARDWARE_HAL_API_VERSION,
    .id = HWC_HARDWARE_MODULE_ID,
    .name = "Exynos 7570 DECON HWC2 HAL",
    .author = "universal7570-arm64",
    .methods = &gModuleMethods,
    .dso = nullptr,
    .reserved = {},
};
