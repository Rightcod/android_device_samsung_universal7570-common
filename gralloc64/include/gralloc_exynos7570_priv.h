/*
 * Shared Samsung Mali gralloc3 private_handle_t definition for Exynos 7570 (64-bit).
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <cutils/native_handle.h>
#include <hardware/gralloc.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EXYNOS7570_PRIV_MAGIC 0x3141592
#define EXYNOS7570_PRIV_FLAGS_USES_HFR_MODE (1u << 6)
#define EXYNOS7570_MAX_FDS 5

typedef struct {
    uint32_t offset, byte_stride, alloc_width, alloc_height;
} exynos7570_plane_info_t;

struct exynos7570_priv_handle {
    /* native_handle */
    int version, numFds, numInts;
    int fds[EXYNOS7570_MAX_FDS];  /* 12: ion fds..., last = attr fd */
    int magic;                    /* 32 */
    int flags;                    /* 36 */
    int width, height;            /* 40, 44 */
    int req_format;               /* 48 */
    int _pad0;
    uint64_t producer_usage;      /* 56 */
    uint64_t consumer_usage;      /* 64 */
    uint64_t internal_format;     /* 72 */
    uint64_t alloc_format;        /* 80 */
    exynos7570_plane_info_t plane_info[3]; /* 88 */
    int sizes[3];                 /* 136 */
    uint32_t stride;              /* 148 */
    uint32_t layer_count;         /* 152 */
    int _pad1;
    uint64_t bases[3];            /* 160 */
    uint64_t backing_store_id;    /* 184 */
    int backing_store_size;       /* 192 */
    int cpu_read, cpu_write;      /* 196, 200 */
    int allocating_pid, remote_pid; /* 204, 208 */
    int ref_count;                /* 212 */
    uint64_t attr_base;           /* 216 */
    int yuv_info;                 /* 224 */
    int fb_fd;                    /* 228 */
    uint64_t offset;              /* 232 */
    int min_pgsz, is_compressible; /* 240, 244 */
    int ion_handles[3];           /* 248 */
    int private_1, private_2;     /* 260, 264 */
    int plane_count;              /* 268 */
};

#ifdef __cplusplus
static_assert(sizeof(struct exynos7570_priv_handle) == 272, "priv_handle size");
static_assert(offsetof(struct exynos7570_priv_handle, magic) == 32, "magic offset");
static_assert(offsetof(struct exynos7570_priv_handle, alloc_format) == 80, "alloc_format offset");
static_assert(offsetof(struct exynos7570_priv_handle, plane_info) == 88, "plane_info offset");
static_assert(offsetof(struct exynos7570_priv_handle, sizes) == 136, "sizes offset");
static_assert(offsetof(struct exynos7570_priv_handle, stride) == 148, "stride offset");
static_assert(offsetof(struct exynos7570_priv_handle, bases) == 160, "bases offset");
static_assert(offsetof(struct exynos7570_priv_handle, backing_store_id) == 184, "backing_store_id offset");
static_assert(offsetof(struct exynos7570_priv_handle, offset) == 232, "offset offset");
#else
_Static_assert(sizeof(struct exynos7570_priv_handle) == 272, "priv_handle size");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, magic) == 32, "magic offset");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, alloc_format) == 80, "alloc_format offset");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, plane_info) == 88, "plane_info offset");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, sizes) == 136, "sizes offset");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, stride) == 148, "stride offset");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, bases) == 160, "bases offset");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, backing_store_id) == 184, "backing_store_id offset");
_Static_assert(__builtin_offsetof(struct exynos7570_priv_handle, offset) == 232, "offset offset");
#endif

static inline struct exynos7570_priv_handle *
exynos7570_priv(buffer_handle_t h)
{
    struct exynos7570_priv_handle *p = (struct exynos7570_priv_handle *)h;
    if (!p || p->version != (int)sizeof(native_handle_t) ||
        p->numFds + p->numInts !=
            (int)(sizeof(*p) - sizeof(native_handle_t)) / 4 ||
        p->numFds < 1 || p->numFds > EXYNOS7570_MAX_FDS ||
        p->magic != EXYNOS7570_PRIV_MAGIC)
        return NULL;
    return p;
}

static inline int
exynos7570_num_ion_fds(const struct exynos7570_priv_handle *p)
{
    return p->numFds - 1;
}

#ifdef __cplusplus
}
#endif
