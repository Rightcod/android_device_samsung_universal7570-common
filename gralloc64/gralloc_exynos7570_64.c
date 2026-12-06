/*
 * 64-bit gralloc0 allocator & mapper module for Exynos 7570 (arm64-only).
 *
 * Implements both:
 *  - alloc_device_t (GRALLOC_HARDWARE_GPU0) backed by /dev/ion (system heap)
 *    producing Samsung Mali gralloc3-compatible private handles;
 *  - gralloc_module_t mapper ops + CrOS perform API for Mesa Panfrost u_gralloc.
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <android/log.h>
#include <gralloc_exynos7570_priv.h>
#include <hardware/gralloc.h>
#include <hardware/hardware.h>

#define LOG_TAG "gralloc.exynos7570-64"
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

#define ALIGN_UP(x, a) (((size_t)(x) + ((size_t)(a) - 1)) & ~((size_t)(a) - 1))

/* Kernel /dev/ion UAPI (drivers/staging/android/uapi/ion.h + exynos_ion.h) */
typedef int ion_user_handle_t;
struct exynos_ion_allocation_data {
    size_t len;
    size_t align;
    unsigned int heap_id_mask;
    unsigned int flags;
    ion_user_handle_t handle;
};
struct exynos_ion_fd_data {
    ion_user_handle_t handle;
    int fd;
};
struct exynos_ion_handle_data {
    ion_user_handle_t handle;
};

#define ION_IOC_MAGIC 'I'
#define ION_IOC_ALLOC _IOWR(ION_IOC_MAGIC, 0, struct exynos_ion_allocation_data)
#define ION_IOC_FREE _IOWR(ION_IOC_MAGIC, 1, struct exynos_ion_handle_data)
#define ION_IOC_SHARE _IOWR(ION_IOC_MAGIC, 4, struct exynos_ion_fd_data)
#define EXYNOS_ION_HEAP_SYSTEM_MASK (1u << 0)

struct exynos7570_alloc_device {
    alloc_device_t base;
    int ion_fd;
    pthread_mutex_t lock;
};

static uint64_t g_next_backing_id = 1;

static int
ion_alloc_dmabuf(int ion_fd, size_t size, int *out_fd)
{
    struct exynos_ion_allocation_data alloc = {
        .len = ALIGN_UP(size, 4096),
        .align = 4096,
        .heap_id_mask = EXYNOS_ION_HEAP_SYSTEM_MASK,
        .flags = 0,
        .handle = 0,
    };
    if (ioctl(ion_fd, ION_IOC_ALLOC, &alloc) < 0) {
        ALOGE("ION_IOC_ALLOC(%zu) failed: %s", alloc.len, strerror(errno));
        return -errno;
    }

    struct exynos_ion_fd_data share = {
        .handle = alloc.handle,
        .fd = -1,
    };
    int ret = 0;
    if (ioctl(ion_fd, ION_IOC_SHARE, &share) < 0 || share.fd < 0) {
        ret = errno ? -errno : -EINVAL;
        ALOGE("ION_IOC_SHARE failed: %s", strerror(-ret));
    }

    struct exynos_ion_handle_data free_req = { .handle = alloc.handle };
    (void)ioctl(ion_fd, ION_IOC_FREE, &free_req);

    if (ret == 0)
        *out_fd = share.fd;
    return ret;
}

static int
map_buffer(struct exynos7570_priv_handle *p)
{
    if (p->flags & EXYNOS7570_PRIV_FLAGS_USES_HFR_MODE)
        return -EINVAL;
    for (int i = 0; i < exynos7570_num_ion_fds(p) && i < 3; i++) {
        if (p->fds[i] < 0 || p->bases[i] || p->sizes[i] <= 0)
            continue;
        void *m = mmap(NULL, p->sizes[i], PROT_READ | PROT_WRITE, MAP_SHARED, p->fds[i], 0);
        if (m == MAP_FAILED) {
            ALOGE("mmap fd%d (%d bytes): %s", i, p->sizes[i], strerror(errno));
            return -errno;
        }
        p->bases[i] = (uintptr_t)m + (i == 0 ? p->offset : 0);
    }
    return 0;
}

static void
unmap_buffer(struct exynos7570_priv_handle *p)
{
    for (int i = 0; i < 3; i++) {
        if (!p->bases[i])
            continue;
        uintptr_t m = (uintptr_t)p->bases[i] - (i == 0 ? p->offset : 0);
        munmap((void *)m, p->sizes[i]);
        p->bases[i] = 0;
    }
}

static int
wait_fence(int fence)
{
    if (fence < 0)
        return 0;
    struct pollfd pfd = { .fd = fence, .events = POLLIN };
    int r;
    do {
        r = poll(&pfd, 1, 3000);
    } while (r < 0 && errno == EINTR);
    close(fence);
    return r > 0 ? 0 : -ETIME;
}

static int
gr_register(gralloc_module_t const *m, buffer_handle_t h)
{
    (void)m;
    struct exynos7570_priv_handle *p = exynos7570_priv(h);
    if (!p)
        return -EINVAL;
    p->bases[0] = p->bases[1] = p->bases[2] = 0;
    p->attr_base = 0;
    return 0;
}

static int
gr_unregister(gralloc_module_t const *m, buffer_handle_t h)
{
    (void)m;
    struct exynos7570_priv_handle *p = exynos7570_priv(h);
    if (!p)
        return -EINVAL;
    unmap_buffer(p);
    return 0;
}

static int
gr_lock(gralloc_module_t const *m, buffer_handle_t h, int usage, int l, int t,
        int w, int hh, void **vaddr)
{
    (void)m;
    (void)usage;
    (void)l;
    (void)t;
    (void)w;
    (void)hh;
    struct exynos7570_priv_handle *p = exynos7570_priv(h);
    if (!p)
        return -EINVAL;
    int r = map_buffer(p);
    if (r)
        return r;
    *vaddr = (void *)(uintptr_t)p->bases[0];
    return 0;
}

static int
gr_unlock(gralloc_module_t const *m, buffer_handle_t h)
{
    (void)m;
    return exynos7570_priv(h) ? 0 : -EINVAL;
}

/* HAL formats with a CPU YCbCr view. */
#define HAL_NV21 0x11
#define MALI_NV12 0x200
#define MALI_NV21 0x201
#define HAL_YV12 0x32315659
#define HAL_YCBCR_420_888 0x23
#define HAL_BLOB 0x21
#define HAL_IMPL_DEFINED 0x22

static bool is_nv12(uint32_t f) { return f == MALI_NV12 || f == 0x105 || f == 0x107 || f == 0x120 || f == 0x121 || f == 0x123; }
static bool is_nv21(uint32_t f) { return f == MALI_NV21 || f == HAL_NV21 || f == 0x11D || f == 0x11E; }
static bool is_yv12(uint32_t f) { return f == HAL_YV12 || f == 0x11C; }

static int
gr_lock_ycbcr(gralloc_module_t const *m, buffer_handle_t h, int usage, int l,
              int t, int w, int hh, struct android_ycbcr *yc)
{
    (void)m;
    (void)usage;
    (void)l;
    (void)t;
    (void)w;
    (void)hh;
    struct exynos7570_priv_handle *p = exynos7570_priv(h);
    if (!p || !yc)
        return -EINVAL;
    int r = map_buffer(p);
    if (r)
        return r;

    uint32_t fmt = (uint32_t)(p->alloc_format & 0xffffffffu);
    uint8_t *b0 = (uint8_t *)(uintptr_t)p->bases[0];
    uint8_t *b1 = (exynos7570_num_ion_fds(p) > 1 && p->bases[1]) ? (uint8_t *)(uintptr_t)p->bases[1] : b0;
    memset(yc, 0, sizeof(*yc));
    yc->y = b0 + p->plane_info[0].offset;
    yc->ystride = p->plane_info[0].byte_stride;

    if (is_yv12(fmt)) {
        yc->cstride = p->plane_info[1].byte_stride;
        yc->chroma_step = 1;
        yc->cr = b0 + p->plane_info[1].offset;
        yc->cb = b0 + p->plane_info[2].offset;
        return 0;
    }
    uint8_t *c = (b1 == b0 ? b0 : b1) + p->plane_info[1].offset;
    yc->cstride = p->plane_info[1].byte_stride;
    if (!yc->cstride && b1 == b0) {
        c = (uint8_t *)yc->y + (size_t)yc->ystride * p->height;
        yc->cstride = yc->ystride;
    }
    yc->chroma_step = 2;
    if (is_nv21(fmt)) {
        yc->cr = c;
        yc->cb = c + 1;
    } else {
        yc->cb = c;
        yc->cr = c + 1;
    }
    return 0;
}

static int
gr_lock_async(gralloc_module_t const *m, buffer_handle_t h, int usage, int l,
              int t, int w, int hh, void **vaddr, int fence)
{
    int r = wait_fence(fence);
    return r ? r : gr_lock(m, h, usage, l, t, w, hh, vaddr);
}

static int
gr_unlock_async(gralloc_module_t const *m, buffer_handle_t h, int *fence)
{
    *fence = -1;
    return gr_unlock(m, h);
}

static int
gr_lock_async_ycbcr(gralloc_module_t const *m, buffer_handle_t h, int usage,
                    int l, int t, int w, int hh, struct android_ycbcr *yc, int fence)
{
    int r = wait_fence(fence);
    return r ? r : gr_lock_ycbcr(m, h, usage, l, t, w, hh, yc);
}

/* ---- Mesa u_gralloc CrOS perform -------------------------------------- */

#define CROS_GRALLOC_DRM_GET_BUFFER_INFO 4
#define CROS_GRALLOC_DRM_GET_USAGE 5

struct cros_gralloc0_buffer_info {
    uint32_t drm_fourcc;
    int num_fds;
    int fds[4];
    uint64_t modifier;
    int offset[4];
    int stride[4];
};

#define fourcc(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

static uint32_t
hal_to_fourcc(uint32_t f)
{
    switch (f) {
    case 1: return fourcc('A', 'B', '2', '4');   /* RGBA_8888 -> ABGR8888 */
    case 2: return fourcc('X', 'B', '2', '4');   /* RGBX_8888 -> XBGR8888 */
    case 3: return fourcc('B', 'G', '2', '4');   /* RGB_888 */
    case 4: return fourcc('R', 'G', '1', '6');   /* RGB_565 */
    case 5: return fourcc('A', 'R', '2', '4');   /* BGRA_8888 -> ARGB8888 */
    case 0x2b: return fourcc('A', 'B', '3', '0');/* RGBA_1010102 */
    default:
        if (is_nv21(f)) return fourcc('N', 'V', '2', '1');
        if (is_nv12(f)) return fourcc('N', 'V', '1', '2');
        if (is_yv12(f)) return fourcc('Y', 'V', '1', '2');
        return 0;
    }
}

static int
gr_perform(struct gralloc_module_t const *m, int op, ...)
{
    (void)m;
    va_list ap;
    va_start(ap, op);
    int ret = -EINVAL;

    if (op == CROS_GRALLOC_DRM_GET_BUFFER_INFO) {
        buffer_handle_t h = va_arg(ap, buffer_handle_t);
        struct cros_gralloc0_buffer_info *info = va_arg(ap, struct cros_gralloc0_buffer_info *);
        struct exynos7570_priv_handle *p = exynos7570_priv(h);
        if (p && info) {
            uint32_t fmt = (uint32_t)(p->alloc_format & 0xffffffffu);
            uint32_t fc = hal_to_fourcc(fmt);
            if (!fc)
                fc = hal_to_fourcc((uint32_t)p->req_format);
            if (fc) {
                memset(info, 0, sizeof(*info));
                info->drm_fourcc = fc;
                info->modifier = 0; /* DRM_FORMAT_MOD_LINEAR */
                int planes = (fc == fourcc('N', 'V', '1', '2') || fc == fourcc('N', 'V', '2', '1')) ? 2
                           : fc == fourcc('Y', 'V', '1', '2') ? 3 : 1;
                info->num_fds = planes;
                for (int i = 0; i < planes; i++) {
                    bool sep = i > 0 && exynos7570_num_ion_fds(p) > i && p->fds[i] >= 0;
                    info->fds[i] = sep ? p->fds[i] : p->fds[0];
                    info->offset[i] = (int)p->plane_info[i].offset + (sep ? 0 : (int)p->offset);
                    info->stride[i] = (int)p->plane_info[i].byte_stride;
                }
                ret = 0;
            } else {
                ALOGE("GET_BUFFER_INFO: unmapped format alloc %#llx req %#x (%dx%d)",
                      (unsigned long long)p->alloc_format, p->req_format, p->width, p->height);
            }
        }
    } else if (op == CROS_GRALLOC_DRM_GET_USAGE) {
        int what = va_arg(ap, int);
        uint32_t *out = va_arg(ap, uint32_t *);
        (void)what;
        if (out) {
            *out = 0;
            ret = 0;
        }
    }
    va_end(ap);
    return ret;
}

/* ---- alloc_device_t (GRALLOC_HARDWARE_GPU0) --------------------------- */

static int
resolve_alloc_layout(int w, int h, int req_format, int usage,
                     uint32_t *out_fmt, uint32_t *out_stride,
                     int *out_plane_cnt, exynos7570_plane_info_t planes[3],
                     size_t *out_size)
{
    if (w <= 0 || h <= 0)
        return -EINVAL;

    uint32_t fmt = (uint32_t)req_format;
    if (fmt == HAL_IMPL_DEFINED) {
        fmt = (usage & GRALLOC_USAGE_HW_VIDEO_ENCODER) ? HAL_NV21 : 1; /* RGBA_8888 */
    } else if (fmt == HAL_YCBCR_420_888) {
        fmt = HAL_NV21;
    }

    memset(planes, 0, sizeof(exynos7570_plane_info_t) * 3);

    if (fmt == HAL_BLOB) {
        if (h != 1)
            return -EINVAL;
        *out_fmt = fmt;
        *out_stride = (uint32_t)w;
        *out_plane_cnt = 1;
        planes[0].offset = 0;
        planes[0].byte_stride = (uint32_t)w;
        planes[0].alloc_width = (uint32_t)w;
        planes[0].alloc_height = 1;
        *out_size = ALIGN_UP((size_t)w, 4096);
        return 0;
    }

    if (is_nv21(fmt) || is_nv12(fmt)) {
        uint32_t ystride = (uint32_t)ALIGN_UP(w, 16);
        uint32_t ah = (uint32_t)ALIGN_UP(h, 2);
        *out_fmt = is_nv12(fmt) ? fmt : HAL_NV21;
        *out_stride = ystride;
        *out_plane_cnt = 2;
        planes[0].offset = 0;
        planes[0].byte_stride = ystride;
        planes[0].alloc_width = ystride;
        planes[0].alloc_height = (uint32_t)h;
        planes[1].offset = ystride * (uint32_t)h;
        planes[1].byte_stride = ystride;
        planes[1].alloc_width = ystride;
        planes[1].alloc_height = ah / 2;
        *out_size = ALIGN_UP((size_t)ystride * h + (size_t)ystride * (ah / 2), 4096);
        return 0;
    }

    if (is_yv12(fmt)) {
        uint32_t ystride = (uint32_t)ALIGN_UP(w, 16);
        uint32_t cstride = (uint32_t)ALIGN_UP(ystride / 2, 16);
        uint32_t ch = (uint32_t)ALIGN_UP(h, 2) / 2;
        *out_fmt = HAL_YV12;
        *out_stride = ystride;
        *out_plane_cnt = 3;
        planes[0].offset = 0;
        planes[0].byte_stride = ystride;
        planes[0].alloc_width = ystride;
        planes[0].alloc_height = (uint32_t)h;
        planes[1].offset = ystride * (uint32_t)h;
        planes[1].byte_stride = cstride;
        planes[1].alloc_width = cstride;
        planes[1].alloc_height = ch;
        planes[2].offset = planes[1].offset + cstride * ch;
        planes[2].byte_stride = cstride;
        planes[2].alloc_width = cstride;
        planes[2].alloc_height = ch;
        *out_size = ALIGN_UP((size_t)planes[2].offset + (size_t)cstride * ch, 4096);
        return 0;
    }

    size_t bpp = 0;
    size_t px_align = 16;
    switch (fmt) {
    case 1: /* RGBA_8888 */
    case 2: /* RGBX_8888 */
    case 5: /* BGRA_8888 */
    case 0x2b: /* RGBA_1010102 */
        bpp = 4;
        px_align = 16; /* 64-byte stride alignment; keeps 720 unchanged */
        break;
    case 3: /* RGB_888 */
        bpp = 3;
        px_align = 64;
        break;
    case 4: /* RGB_565 */
        bpp = 2;
        px_align = 32; /* 64-byte stride alignment */
        break;
    case 0x16: /* RGBA_FP16 */
        bpp = 8;
        px_align = 8;
        break;
    default:
        return -EINVAL;
    }

    uint32_t pstride = (uint32_t)ALIGN_UP(w, px_align);
    uint32_t bstride = pstride * (uint32_t)bpp;
    uint32_t ah = (uint32_t)ALIGN_UP(h, 2);
    *out_fmt = fmt;
    *out_stride = pstride;
    *out_plane_cnt = 1;
    planes[0].offset = 0;
    planes[0].byte_stride = bstride;
    planes[0].alloc_width = pstride;
    planes[0].alloc_height = ah;
    *out_size = ALIGN_UP((size_t)bstride * ah, 4096);
    return 0;
}

static int
gr_alloc(alloc_device_t *dev, int w, int h, int format, int usage,
         buffer_handle_t *handle, int *stride)
{
    if (!dev || !handle || !stride)
        return -EINVAL;

    uint32_t resolved_fmt = 0, px_stride = 0;
    int plane_cnt = 1;
    exynos7570_plane_info_t planes[3];
    size_t alloc_size = 0;
    int r = resolve_alloc_layout(w, h, format, usage,
                                 &resolved_fmt, &px_stride, &plane_cnt, planes, &alloc_size);
    if (r) {
        ALOGE("unsupported alloc request: %dx%d fmt=%#x usage=%#x", w, h, format, usage);
        return r;
    }

    struct exynos7570_alloc_device *adev = (struct exynos7570_alloc_device *)dev;
    int buf_fd = -1;
    int attr_fd = -1;

    pthread_mutex_lock(&adev->lock);
    r = ion_alloc_dmabuf(adev->ion_fd, alloc_size, &buf_fd);
    if (r == 0)
        r = ion_alloc_dmabuf(adev->ion_fd, 4096, &attr_fd);
    pthread_mutex_unlock(&adev->lock);

    if (r) {
        if (buf_fd >= 0) close(buf_fd);
        if (attr_fd >= 0) close(attr_fd);
        return r;
    }

    struct exynos7570_priv_handle *p = calloc(1, sizeof(*p));
    if (!p) {
        close(buf_fd);
        close(attr_fd);
        return -ENOMEM;
    }

    p->version = (int)sizeof(native_handle_t);
    p->numFds = 2;
    p->numInts = (int)(sizeof(*p) - sizeof(native_handle_t)) / 4 - p->numFds;
    p->fds[0] = buf_fd;
    p->fds[1] = attr_fd;
    p->fds[2] = p->fds[3] = p->fds[4] = -1;
    p->magic = EXYNOS7570_PRIV_MAGIC;
    p->width = w;
    p->height = h;
    p->req_format = format;
    p->producer_usage = (uint64_t)(uint32_t)usage;
    p->consumer_usage = (uint64_t)(uint32_t)usage;
    p->internal_format = resolved_fmt;
    p->alloc_format = resolved_fmt;
    memcpy(p->plane_info, planes, sizeof(planes));
    p->sizes[0] = (int)alloc_size;
    p->stride = px_stride;
    p->layer_count = 1;
    uint64_t seq = __atomic_fetch_add(&g_next_backing_id, 1, __ATOMIC_RELAXED);
    p->backing_store_id = ((uint64_t)getpid() << 32) | (seq & 0xffffffffULL);
    p->backing_store_size = (int)alloc_size;
    p->allocating_pid = getpid();
    p->ref_count = 1;
    p->fb_fd = -1;
    p->min_pgsz = 4096;
    p->plane_count = plane_cnt;

    *handle = (buffer_handle_t)p;
    *stride = (int)px_stride;
    return 0;
}

static int
gr_free(alloc_device_t *dev, buffer_handle_t handle)
{
    (void)dev;
    struct exynos7570_priv_handle *p = exynos7570_priv(handle);
    if (!p)
        return -EINVAL;
    unmap_buffer(p);
    for (int i = 0; i < p->numFds; i++) {
        if (p->fds[i] >= 0) {
            close(p->fds[i]);
            p->fds[i] = -1;
        }
    }
    free(p);
    return 0;
}

static void
gr_dump(alloc_device_t *dev, char *buff, int buff_len)
{
    (void)dev;
    if (buff && buff_len > 0)
        snprintf(buff, (size_t)buff_len, "gralloc.exynos7570-64 ION allocator\n");
}

static int
gr_alloc_close(struct hw_device_t *dev)
{
    struct exynos7570_alloc_device *adev = (struct exynos7570_alloc_device *)dev;
    if (!adev)
        return 0;
    if (adev->ion_fd >= 0)
        close(adev->ion_fd);
    pthread_mutex_destroy(&adev->lock);
    free(adev);
    return 0;
}

static int
gr_open(const hw_module_t *module, const char *name, hw_device_t **device)
{
    if (!module || !name || !device)
        return -EINVAL;

    if (strcmp(name, GRALLOC_HARDWARE_GPU0) != 0)
        return -EINVAL;

    int ion_fd = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (ion_fd < 0) {
        ALOGE("open(/dev/ion) failed: %s", strerror(errno));
        return -errno;
    }

    struct exynos7570_alloc_device *adev = calloc(1, sizeof(*adev));
    if (!adev) {
        close(ion_fd);
        return -ENOMEM;
    }

    adev->ion_fd = ion_fd;
    pthread_mutex_init(&adev->lock, NULL);

    adev->base.common.tag = HARDWARE_DEVICE_TAG;
    adev->base.common.version = 0;
    adev->base.common.module = (hw_module_t *)module;
    adev->base.common.close = gr_alloc_close;
    adev->base.alloc = gr_alloc;
    adev->base.free = gr_free;
    adev->base.dump = gr_dump;

    *device = &adev->base.common;
    ALOGI("Opened 64-bit gralloc ION allocator");
    return 0;
}

static struct hw_module_methods_t gr_methods = { .open = gr_open };

__attribute__((visibility("default"))) gralloc_module_t HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = GRALLOC_MODULE_API_VERSION_0_3,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = GRALLOC_HARDWARE_MODULE_ID,
        .name = "CrOS Gralloc", /* Mesa u_gralloc keys its perform API on this */
        .author = "universal7570-arm64",
        .methods = &gr_methods,
    },
    .registerBuffer = gr_register,
    .unregisterBuffer = gr_unregister,
    .lock = gr_lock,
    .unlock = gr_unlock,
    .perform = gr_perform,
    .lock_ycbcr = gr_lock_ycbcr,
    .lockAsync = gr_lock_async,
    .unlockAsync = gr_unlock_async,
    .lockAsync_ycbcr = gr_lock_async_ycbcr,
};
