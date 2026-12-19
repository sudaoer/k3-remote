#define _GNU_SOURCE
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <errno.h>
#include <endian.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { PRIMARY = 1, MAX_PROPS = 64 };

struct plane {
    uint32_t id, props[MAX_PROPS];
    uint64_t values[MAX_PROPS];
    int type, fb;
    struct drm_mode_fb_cmd2 info;
};

static int card, width, height;
static struct plane primary;

static int properties(struct plane *p)
{
    struct drm_mode_obj_get_properties req = {
        .obj_id = p->id, .obj_type = DRM_MODE_OBJECT_PLANE,
        .props_ptr = (uintptr_t)p->props, .prop_values_ptr = (uintptr_t)p->values,
        .count_props = MAX_PROPS
    };
    if (ioctl(card, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &req) || req.count_props > MAX_PROPS)
        return -1;
    return (int)req.count_props;
}

static int discover(void)
{
    struct drm_set_client_cap cap = {.capability = DRM_CLIENT_CAP_ATOMIC, .value = 1};
    uint32_t ids[16];
    struct drm_mode_get_plane_res planes = {.plane_id_ptr = (uintptr_t)ids, .count_planes = 16};
    if (ioctl(card, DRM_IOCTL_SET_CLIENT_CAP, &cap) ||
        ioctl(card, DRM_IOCTL_MODE_GETPLANERESOURCES, &planes) || planes.count_planes > 16)
        return -1;
    for (unsigned i = 0; i < planes.count_planes; ++i) {
        struct plane p = {.id = ids[i], .fb = -1};
        int n = properties(&p);
        for (int j = 0; j < n; ++j) {
            struct drm_mode_get_property prop = {.prop_id = p.props[j]};
            if (ioctl(card, DRM_IOCTL_MODE_GETPROPERTY, &prop)) return -1;
            if (!strcmp(prop.name, "type")) p.type = p.values[j];
            if (!strcmp(prop.name, "FB_ID")) p.fb = j;
        }
        if (p.type == PRIMARY && p.fb >= 0) primary = p;
    }
    if (primary.id) return 0;
    errno = ENODEV;
    return -1;
}

static int get_fb(struct plane *p, uint32_t id)
{
    p->info = (struct drm_mode_fb_cmd2){.fb_id = id};
    if (ioctl(card, DRM_IOCTL_MODE_GETFB2, &p->info)) return 0;
    if (!p->info.handles[0]) {
        fprintf(stderr, "读取 DRM 帧缓冲需要 DRM master 或 CAP_SYS_ADMIN\n");
        exit(1);
    }
    return 1;
}

static int linear_rgb(const struct drm_mode_fb_cmd2 *f)
{
    return (f->pixel_format == DRM_FORMAT_XRGB8888 || f->pixel_format == DRM_FORMAT_ARGB8888) &&
           !f->modifier[0] && f->pitches[0] >= f->width * 4;
}

static uint32_t wait_for_fb(uint32_t previous)
{
    for (int i = 0;; ++i) {
        if (properties(&primary) <= primary.fb) return 0;
        uint32_t current = primary.values[primary.fb];
        if (current != previous || i == 10) return current;
        usleep(100);
    }
}

static int send_prime(int tty)
{
    struct pollfd peer = {.fd = STDOUT_FILENO};
    if (poll(&peer, 1, 0) > 0) return 0;
    uint32_t previous = tty ? 0 : primary.info.fb_id;
    uint32_t id = wait_for_fb(previous);
    // 软件光标和应用重绘可能连续提交两次，第二次还可能复用上一帧的缓冲区。
    if (previous && id && id != previous) id = wait_for_fb(id);
    if (!id || !get_fb(&primary, id)) return 1;
    struct drm_mode_fb_cmd2 *f = &primary.info;
    struct drm_gem_close release = {.handle = f->handles[0]};
    // 切换显示模式时，旧尺寸的帧不能交给当前编码通道。
    if (f->width != (unsigned)width || f->height != (unsigned)height) {
        ioctl(card, DRM_IOCTL_GEM_CLOSE, &release);
        return 1;
    }
    if (!linear_rgb(f) || f->offsets[0] || f->pitches[0] != f->width * 4) {
        fprintf(stderr, "MPP 不支持当前 DRM 帧缓冲布局\n");
        return -1;
    }
    struct drm_prime_handle prime = {.handle = f->handles[0], .flags = DRM_CLOEXEC};
    if (ioctl(card, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime)) {
        perror("DRM_IOCTL_PRIME_HANDLE_TO_FD");
        return -1;
    }
    ioctl(card, DRM_IOCTL_GEM_CLOSE, &release);
    // FB_ID 已切换时，GPU 对新缓冲区的写入仍可能尚未完成。
    struct pollfd ready = {.fd = prime.fd, .events = POLLIN};
    if (poll(&ready, 1, 100) <= 0 || !(ready.revents & POLLIN)) {
        close(prime.fd);
        return 1;
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t timestamp = htobe64(now.tv_sec * 1000000ULL + now.tv_nsec / 1000);
    struct iovec data = {&timestamp, sizeof timestamp};
    union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(int))]; } control = {0};
    struct msghdr msg = {
        .msg_iov = &data, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof(control)
    };
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &prime.fd, sizeof(prime.fd));
    ssize_t n;
    do {
        n = sendmsg(STDOUT_FILENO, &msg, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    int result = n == sizeof timestamp ? 1 : errno == EPIPE || errno == ECONNRESET ? 0 : -1;
    if (result < 0) perror("sendmsg");
    close(prime.fd);
    return result;
}

int main(int argc, char **argv)
{
    int tty = argc == 5 && !strcmp(argv[4], "--tty");
    if ((!tty && argc != 4) || sscanf(argv[2], "%dx%d", &width, &height) != 2 ||
        width <= 0 || width > 1920 || height <= 0 || height > 1080) return 1;
    int fps = atoi(argv[3]);
    if (fps != 30 && fps != 60) return 1;
    card = open(argv[1], O_RDWR | O_CLOEXEC);
    // 在文本控制台上首次打开主节点时，主动让出可能自动取得的 DRM master。
    if (card >= 0) ioctl(card, DRM_IOCTL_DROP_MASTER, 0);
    if (card < 0 || discover()) {
        perror("DRM");
        return 1;
    }
    struct timespec next, now;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        int result = send_prime(tty);
        if (result <= 0) return result < 0;
        if (!tty) {
            // VKMS 的单个 CRTC 使用管线 0，按实际刷新节拍采集。
            union drm_wait_vblank vblank = {
                .request = {.type = _DRM_VBLANK_RELATIVE, .sequence = 1}
            };
            if (!ioctl(card, DRM_IOCTL_WAIT_VBLANK, &vblank)) continue;
            // 切换终端时 CRTC 可能短暂关闭。
            clock_gettime(CLOCK_MONOTONIC, &next);
        }
        next.tv_nsec += 1000000000/fps;
        if (next.tv_nsec >= 1000000000) {
            ++next.tv_sec;
            next.tv_nsec -= 1000000000;
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        if (next.tv_sec < now.tv_sec || (next.tv_sec == now.tv_sec && next.tv_nsec < now.tv_nsec))
            next = now;
        else
            clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
}
