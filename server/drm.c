#define _GNU_SOURCE
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { PRIMARY = 1, CURSOR = 2, MAX_PROPS = 64 };

struct plane {
    uint32_t id, props[MAX_PROPS];
    uint64_t values[MAX_PROPS];
    int type, fb, x, y;
    struct drm_mode_fb_cmd2 info;
    unsigned char *pixels;
    size_t length;
    int prime_fd;
};

static int card, width, height;
static struct plane primary = {.prime_fd = -1}, cursor = {.prime_fd = -1};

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
        struct plane p = {.id = ids[i], .fb = -1, .x = -1, .y = -1, .prime_fd = -1};
        int n = properties(&p);
        for (int j = 0; j < n; ++j) {
            struct drm_mode_get_property prop = {.prop_id = p.props[j]};
            if (ioctl(card, DRM_IOCTL_MODE_GETPROPERTY, &prop)) return -1;
            if (!strcmp(prop.name, "type")) p.type = p.values[j];
            if (!strcmp(prop.name, "FB_ID")) p.fb = j;
            if (!strcmp(prop.name, "CRTC_X")) p.x = j;
            if (!strcmp(prop.name, "CRTC_Y")) p.y = j;
        }
        if (p.fb < 0 || p.x < 0 || p.y < 0) continue;
        if (p.type == PRIMARY) primary = p;
        if (p.type == CURSOR) cursor = p;
    }
    if (primary.id) return 0;
    errno = ENODEV;
    return -1;
}

static void unmap(struct plane *p)
{
    if (p->pixels) munmap(p->pixels, p->length);
    p->pixels = NULL;
    if (p->prime_fd >= 0) close(p->prime_fd);
    p->prime_fd = -1;
}

static void sync_read(struct plane *p, uint64_t phase)
{
    if (p->prime_fd < 0) return;
    struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_READ | phase};
    while (ioctl(p->prime_fd, DMA_BUF_IOCTL_SYNC, &sync) < 0) {
        if (errno == EINTR || errno == EAGAIN) continue;
        perror("DMA_BUF_IOCTL_SYNC");
        exit(1);
    }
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

static int send_prime(void)
{
    struct pollfd peer = {.fd = STDOUT_FILENO};
    if (poll(&peer, 1, 0) > 0) return 0;
    uint32_t previous = primary.info.fb_id;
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
    char byte = 0;
    struct iovec data = {&byte, 1};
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
    int result = n == 1 ? 1 : errno == EPIPE || errno == ECONNRESET ? 0 : -1;
    if (result < 0) perror("sendmsg");
    close(prime.fd);
    return result;
}

static int refresh(struct plane *p)
{
    if (!p->id || properties(p) <= p->fb || !p->values[p->fb]) {
        unmap(p);
        return 0;
    }
    uint32_t id = p->values[p->fb];
    if (p->pixels && p->info.fb_id == id) return 1;
    unmap(p);
    if (!get_fb(p, id)) return 0;
    struct drm_mode_fb_cmd2 *f = &p->info;
    struct drm_mode_map_dumb map = {.handle = f->handles[0]};
    if (linear_rgb(f)) {
        p->length = f->offsets[0] + (size_t)f->pitches[0] * f->height;
        if (!ioctl(card, DRM_IOCTL_MODE_MAP_DUMB, &map))
            p->pixels = mmap(NULL, p->length, PROT_READ, MAP_SHARED, card, map.offset);
        // VKMS 从 GPU 导入的帧缓冲需通过 DMA-BUF 文件描述符映射。
        if (!p->pixels || p->pixels == MAP_FAILED) {
            struct drm_prime_handle prime = {.handle = f->handles[0], .flags = DRM_CLOEXEC};
            if (!ioctl(card, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime)) {
                p->prime_fd = prime.fd;
                p->pixels = mmap(NULL, p->length, PROT_READ, MAP_SHARED, prime.fd, 0);
            }
        }
        if (p->pixels == MAP_FAILED) p->pixels = NULL;
    }
    // 映射持有对象引用，GETFB2 返回的临时句柄可立即释放。
    struct drm_gem_close close_req = {.handle = map.handle};
    ioctl(card, DRM_IOCTL_GEM_CLOSE, &close_req);
    if (!p->pixels) {
        fprintf(stderr, "无法映射 DRM 帧缓冲 %u，格式 %.4s\n", id, (char *)&f->pixel_format);
        exit(1);
    }
    return 1;
}

static unsigned char *row(struct plane *p, int y)
{
    return p->pixels + p->info.offsets[0] + (size_t)y * p->info.pitches[0];
}

static void composite(unsigned char *dst)
{
    int x = (int32_t)cursor.values[cursor.x], y = (int32_t)cursor.values[cursor.y];
    for (int j = y < 0 ? -y : 0; j < (int)cursor.info.height && y+j < height; ++j) {
        unsigned char *src = row(&cursor, j);
        for (int i = x < 0 ? -x : 0; i < (int)cursor.info.width && x+i < width; ++i) {
            unsigned char *s = src + i*4;
            if (!s[3]) continue;
            unsigned char *d = dst + ((y+j)*width + x+i)*4;
            for (int k = 0; k < 3; ++k)
                d[k] = s[k] + (d[k]*(255-s[3])+127)/255;
        }
    }
}

static unsigned char *frame(unsigned char *buf)
{
    if (!refresh(&primary)) {
        unmap(&cursor);
        return memset(buf, 0, width*height*4);
    }
    int w = primary.info.width, h = primary.info.height;
    sync_read(&primary, DMA_BUF_SYNC_START);
    if (w == width && h == height) {
        int has_cursor = refresh(&cursor);
        if (!has_cursor && primary.info.pitches[0] == (unsigned)width*4)
            return row(&primary, 0);
        for (int y = 0; y < height; ++y)
            memcpy(buf + y*width*4, row(&primary, y), width*4);
        if (has_cursor) {
            sync_read(&cursor, DMA_BUF_SYNC_START);
            composite(buf);
            sync_read(&cursor, DMA_BUF_SYNC_END);
        }
        return buf;
    }
    // 切换到控制台时，fbcon 的分辨率可能不同于视频流。
    unmap(&cursor);
    int dw = width, dh = height;
    if (w*height > h*width) dh = h*width/w;
    else dw = w*height/h;
    memset(buf, 0, width*height*4);
    int columns[1920];
    for (int x = 0; x < dw; ++x) columns[x] = x*w/dw;
    for (int y = 0; y < dh; ++y) {
        uint32_t *src = (uint32_t *)row(&primary, y*h/dh);
        uint32_t *dst = (uint32_t *)buf + (y+(height-dh)/2)*width + (width-dw)/2;
        for (int x = 0; x < dw; ++x) dst[x] = src[columns[x]];
    }
    return buf;
}

static int send_raw(unsigned char *buf, size_t bytes)
{
    unsigned char *data = frame(buf);
    int result = 1;
    for (size_t off = 0; off < bytes;) {
        ssize_t n = write(STDOUT_FILENO, data+off, bytes-off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            result = n < 0 && errno == EPIPE ? 0 : -1;
            break;
        }
        off += n;
    }
    sync_read(&primary, DMA_BUF_SYNC_END);
    return result;
}

int main(int argc, char **argv)
{
    int prime = argc == 5 && !strcmp(argv[4], "--prime");
    if ((!prime && argc != 4) || sscanf(argv[2], "%dx%d", &width, &height) != 2 ||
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
    size_t bytes = width*height*4;
    unsigned char *buf = prime ? NULL : malloc(bytes);
    if (!prime && !buf) return 1;
    // 管道关闭时让 write 返回 EPIPE，以便结束 DMA-BUF 读取。
    signal(SIGPIPE, SIG_IGN);
    struct timespec next, now;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        int result = prime ? send_prime() : send_raw(buf, bytes);
        if (result <= 0) return result < 0;
        if (prime) {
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
