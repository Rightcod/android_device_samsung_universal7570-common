/*
 * Clean-room 64-bit wlbtd (Samsung SCSC WLBT / mx140 generic netlink helper daemon).
 * SPDX-License-Identifier: MIT
 */

#define LOG_TAG "wlbtd"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <unistd.h>

#include <android/log.h>
#include <netlink/attr.h>
#include <netlink/genl/ctrl.h>
#include <netlink/genl/genl.h>
#include <netlink/msg.h>
#include <netlink/netlink.h>
#include <netlink/socket.h>

#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define SCSC_MDP_FAMILY "scsc_mdp_family"
#define SCSC_MDP_GRP "scsc_mdp_grp"

/* Kernel drivers/misc/samsung/scsc/scsc_wlbtd.h ABI */
enum {
    ATTR_UNSPEC = 0,
    ATTR_STR = 1,
    ATTR_INT = 2,
    ATTR_PATH = 3,
    ATTR_CONTENT = 4,
    ATTR_INT8 = 5,
    __ATTR_MAX,
};

enum {
    EVENT_UNSPEC = 0,
    EVENT_SCSC = 1,
    EVENT_SYSTEM_PROPERTY = 2,
    EVENT_WRITE_FILE = 3,
    EVENT_SABLE = 4,
    __EVENT_MAX,
};

enum {
    SCSC_WLBTD_ERR_PARSE_FAILED = 0,
    SCSC_WLBTD_FW_PANIC_ERR_SCRIPT_FILE_NOT_FOUND = 2,
    SCSC_WLBTD_OTHER_ERR_SCRIPT_FILE_NOT_FOUND = 9,
};

#define SCSC_LOG_FW_PANIC 1

struct wlbtd_ctx {
    struct nl_sock *sk;
    int family_id;
};

static int send_reply_str_u32(struct wlbtd_ctx *ctx, uint8_t cmd,
                              const char *str_val, uint32_t int_val)
{
    struct nl_msg *msg = nlmsg_alloc();
    if (!msg) return -ENOMEM;

    if (!genlmsg_put(msg, 0, 0, ctx->family_id, 0, 0, cmd, 1)) {
        nlmsg_free(msg);
        return -ENOMEM;
    }
    if (nla_put_string(msg, ATTR_STR, str_val ? str_val : "") < 0 ||
        nla_put_u32(msg, ATTR_INT, int_val) < 0) {
        nlmsg_free(msg);
        return -EMSGSIZE;
    }
    int rc = nl_send_auto(ctx->sk, msg);
    nlmsg_free(msg);
    return rc < 0 ? rc : 0;
}

static int send_reply_sable(struct wlbtd_ctx *ctx, const char *str_val, uint16_t status)
{
    struct nl_msg *msg = nlmsg_alloc();
    if (!msg) return -ENOMEM;

    if (!genlmsg_put(msg, 0, 0, ctx->family_id, 0, 0, EVENT_SABLE, 1)) {
        nlmsg_free(msg);
        return -ENOMEM;
    }
    if (nla_put_string(msg, ATTR_STR, str_val ? str_val : "") < 0 ||
        nla_put_u16(msg, ATTR_INT, status) < 0) {
        nlmsg_free(msg);
        return -EMSGSIZE;
    }
    int rc = nl_send_auto(ctx->sk, msg);
    nlmsg_free(msg);
    return rc < 0 ? rc : 0;
}

static int send_reply_write_file(struct wlbtd_ctx *ctx, const char *path)
{
    struct nl_msg *msg = nlmsg_alloc();
    if (!msg) return -ENOMEM;

    if (!genlmsg_put(msg, 0, 0, ctx->family_id, 0, 0, EVENT_WRITE_FILE, 1)) {
        nlmsg_free(msg);
        return -ENOMEM;
    }
    if (nla_put_string(msg, ATTR_PATH, path ? path : "") < 0) {
        nlmsg_free(msg);
        return -EMSGSIZE;
    }
    int rc = nl_send_auto(ctx->sk, msg);
    nlmsg_free(msg);
    return rc < 0 ? rc : 0;
}

static void handle_system_property(struct wlbtd_ctx *ctx, struct nlattr **attrs)
{
    const char *prop = attrs[ATTR_STR] ? nla_get_string(attrs[ATTR_STR]) : NULL;
    char val[PROP_VALUE_MAX] = {0};

    if (prop && prop[0]) {
        __system_property_get(prop, val);
    }
    if (!val[0]) {
        snprintf(val, sizeof(val), "user");
    }
    ALOGI("EVENT_SYSTEM_PROPERTY %s=%s", prop ? prop : "(null)", val);

    struct nl_msg *msg = nlmsg_alloc();
    if (!msg) return;
    if (genlmsg_put(msg, 0, 0, ctx->family_id, 0, 0, EVENT_SYSTEM_PROPERTY, 1) &&
        nla_put_string(msg, ATTR_STR, val) == 0) {
        nl_send_auto(ctx->sk, msg);
    }
    nlmsg_free(msg);
}

static void handle_write_file(struct wlbtd_ctx *ctx, struct nlattr **attrs)
{
    const char *path = attrs[ATTR_PATH] ? nla_get_string(attrs[ATTR_PATH]) : NULL;
    const char *content = attrs[ATTR_CONTENT] ? nla_get_string(attrs[ATTR_CONTENT]) : "";
    if (path && path[0]) {
        FILE *fp = fopen(path, "w");
        if (fp) {
            fputs(content, fp);
            fclose(fp);
            ALOGI("EVENT_WRITE_FILE wrote %s", path);
        } else {
            ALOGE("EVENT_WRITE_FILE open(%s) failed: %s", path, strerror(errno));
        }
    }
    send_reply_write_file(ctx, path ? path : "");
}

static void handle_scsc(struct wlbtd_ctx *ctx, struct nlattr **attrs)
{
    const char *arg = attrs[ATTR_STR] ? nla_get_string(attrs[ATTR_STR]) : "";
    ALOGI("EVENT_SCSC (%s)", arg);
    send_reply_str_u32(ctx, EVENT_SCSC, arg[0] ? arg : "done", 0);
}

static void handle_sable(struct wlbtd_ctx *ctx, struct nlattr **attrs)
{
    uint8_t trigger = attrs[ATTR_INT8] ? nla_get_u8(attrs[ATTR_INT8]) : 0;
    uint16_t reason = attrs[ATTR_INT] ? nla_get_u16(attrs[ATTR_INT]) : 0;
    ALOGI("EVENT_SABLE trigger=%u reason=%#x", trigger, reason);
    uint16_t status = (trigger == SCSC_LOG_FW_PANIC)
        ? SCSC_WLBTD_FW_PANIC_ERR_SCRIPT_FILE_NOT_FOUND
        : SCSC_WLBTD_OTHER_ERR_SCRIPT_FILE_NOT_FOUND;
    send_reply_sable(ctx, "ok", status);
}

static int recv_msg_cb(struct nl_msg *msg, void *arg)
{
    struct wlbtd_ctx *ctx = (struct wlbtd_ctx *)arg;
    struct nlmsghdr *nlh = nlmsg_hdr(msg);
    struct genlmsghdr *ghdr = genlmsg_hdr(nlh);
    struct nlattr *attrs[__ATTR_MAX] = {0};

    int err = genlmsg_parse(nlh, 0, attrs, __ATTR_MAX - 1, NULL);
    if (err < 0) {
        ALOGE("genlmsg_parse failed: %s", nl_geterror(err));
        return NL_OK;
    }

    switch (ghdr->cmd) {
    case EVENT_SCSC:
        handle_scsc(ctx, attrs);
        break;
    case EVENT_SYSTEM_PROPERTY:
        handle_system_property(ctx, attrs);
        break;
    case EVENT_WRITE_FILE:
        handle_write_file(ctx, attrs);
        break;
    case EVENT_SABLE:
        handle_sable(ctx, attrs);
        break;
    default:
        break;
    }
    return NL_OK;
}

int main(void)
{
    struct wlbtd_ctx ctx = { .sk = NULL, .family_id = -1 };
    ctx.sk = nl_socket_alloc();
    if (!ctx.sk) {
        ALOGE("nl_socket_alloc failed");
        return 1;
    }

    nl_socket_disable_seq_check(ctx.sk);
    nl_socket_modify_cb(ctx.sk, NL_CB_VALID, NL_CB_CUSTOM, recv_msg_cb, &ctx);

    int err = genl_connect(ctx.sk);
    if (err < 0) {
        ALOGE("genl_connect failed: %s", nl_geterror(err));
        nl_socket_free(ctx.sk);
        return 1;
    }

    int grp_id = -1;
    for (int i = 0; i < 10; i++) {
        ctx.family_id = genl_ctrl_resolve(ctx.sk, SCSC_MDP_FAMILY);
        grp_id = genl_ctrl_resolve_grp(ctx.sk, SCSC_MDP_FAMILY, SCSC_MDP_GRP);
        if (ctx.family_id >= 0 && grp_id >= 0) break;
        sleep(1);
    }
    if (ctx.family_id < 0 || grp_id < 0) {
        ALOGE("SCSC netlink family/group unavailable (fam=%d grp=%d); idling",
              ctx.family_id, grp_id);
        for (;;) sleep(3600);
    }

    err = nl_socket_add_memberships(ctx.sk, grp_id, 0);
    if (err < 0) {
        ALOGE("nl_socket_add_memberships(%d) failed: %s", grp_id, nl_geterror(err));
        nl_socket_free(ctx.sk);
        return 1;
    }

    ALOGI("wlbtd 64-bit started (family=%d grp=%d)", ctx.family_id, grp_id);
    for (;;) {
        err = nl_recvmsgs_default(ctx.sk);
        if (err < 0 && err != -NLE_AGAIN && err != -NLE_INTR) {
            ALOGE("nl_recvmsgs_default failed: %s", nl_geterror(err));
            usleep(100000);
        }
    }
    return 0;
}
