#ifndef K3_INPUT_H
#define K3_INPUT_H

#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int keyboard_fd = 3, mouse_fd = 4;
static int offset_x, offset_y, remote_w, remote_h, desktop_w, desktop_h;
static unsigned char pressed[BTN_MIDDLE + 1];

static void emit_input(int fd, unsigned short type, unsigned short code, int value)
{
    struct input_event ev = {.type = type, .code = code, .value = value};
    ssize_t n;
    do {
        n = write(fd, &ev, sizeof ev);
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        perror("uinput");
}

static void key_state(int code, int down)
{
    int fd = code >= BTN_MOUSE ? mouse_fd : keyboard_fd;
    emit_input(fd, EV_KEY, code, down);
    emit_input(fd, EV_SYN, SYN_REPORT, 0);
    pressed[code] = down;
}

static void input_release(void)
{
    for (int i = 0; i <= BTN_MIDDLE; ++i)
        if (pressed[i])
            key_state(i, 0);
}

static void input_close(void)
{
    input_release();
    if (mouse_fd >= 0)
        close(mouse_fd);
    if (keyboard_fd >= 0)
        close(keyboard_fd);
    keyboard_fd = mouse_fd = -1;
}

static int setup_device(int fd, const char *name, int product)
{
    struct uinput_setup setup = {
        .id = {.bustype = BUS_VIRTUAL, .vendor = 1, .product = product, .version = 1}
    };
    snprintf(setup.name, sizeof setup.name, "%s", name);
    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0)
        return -1;
    return ioctl(fd, UI_DEV_CREATE);
}

static int supported_key(int key)
{
    return (key >= KEY_ESC && key <= KEY_DELETE) ||
           (key >= KEY_LEFTMETA && key <= KEY_COMPOSE);
}

static int input_open(void)
{
    fcntl(keyboard_fd, F_SETFD, FD_CLOEXEC);
    if (keyboard_fd < 0 || ioctl(keyboard_fd, UI_SET_EVBIT, EV_KEY) < 0)
        goto fail;
    for (int key = KEY_ESC; key <= KEY_COMPOSE; ++key)
        if (supported_key(key) && ioctl(keyboard_fd, UI_SET_KEYBIT, key) < 0)
            goto fail;
    if (setup_device(keyboard_fd, "K3 Remote Keyboard", 1) < 0)
        goto fail;

    fcntl(mouse_fd, F_SETFD, FD_CLOEXEC);
    if (mouse_fd < 0 || ioctl(mouse_fd, UI_SET_EVBIT, EV_KEY) < 0 ||
        ioctl(mouse_fd, UI_SET_KEYBIT, BTN_LEFT) < 0 ||
        ioctl(mouse_fd, UI_SET_KEYBIT, BTN_MIDDLE) < 0 ||
        ioctl(mouse_fd, UI_SET_KEYBIT, BTN_RIGHT) < 0 ||
        ioctl(mouse_fd, UI_SET_EVBIT, EV_REL) < 0 ||
        ioctl(mouse_fd, UI_SET_RELBIT, REL_X) < 0 ||
        ioctl(mouse_fd, UI_SET_RELBIT, REL_Y) < 0 ||
        ioctl(mouse_fd, UI_SET_RELBIT, REL_WHEEL) < 0 ||
        ioctl(mouse_fd, UI_SET_EVBIT, EV_ABS) < 0 ||
        ioctl(mouse_fd, UI_SET_PROPBIT, INPUT_PROP_POINTER) < 0)
        goto fail;
    for (int axis = ABS_X; axis <= ABS_Y; ++axis) {
        struct uinput_abs_setup abs = {.code = axis, .absinfo.maximum = 65535};
        if (ioctl(mouse_fd, UI_ABS_SETUP, &abs) < 0)
            goto fail;
    }
    if (setup_device(mouse_fd, "K3 Remote Mouse", 2) < 0)
        goto fail;
    return 0;

fail:
    {
        int saved = errno;
        input_close();
        errno = saved;
        return -1;
    }
}

static int absolute_axis(int pixel, int pixels, int offset, int logical, int desktop)
{
    // 将视频像素中心映射到虚拟输出在整个逻辑桌面中的位置。
    long long position = 65536LL * offset + (2LL * pixel + 1) * 32768 * logical / pixels;
    return position / desktop;
}

static void input_event(const unsigned char *p, int width, int height)
{
    static const int buttons[] = {0, BTN_LEFT, BTN_MIDDLE, BTN_RIGHT};
    int down = p[1], code = (p[2] << 8) | p[3], y = (p[4] << 8) | p[5];
    if (down > 1)
        return;
    switch (p[0]) {
    case 1:
        if (code >= width || y >= height)
            return;
        emit_input(mouse_fd, EV_ABS, ABS_X, absolute_axis(code, width, offset_x, remote_w, desktop_w));
        emit_input(mouse_fd, EV_ABS, ABS_Y, absolute_axis(y, height, offset_y, remote_h, desktop_h));
        emit_input(mouse_fd, EV_SYN, SYN_REPORT, 0);
        break;
    case 2:
        if (code >= 1 && code <= 3)
            key_state(buttons[code], down);
        else if (down && (code == 4 || code == 5)) {
            emit_input(mouse_fd, EV_REL, REL_WHEEL, code == 4 ? 1 : -1);
            emit_input(mouse_fd, EV_SYN, SYN_REPORT, 0);
        }
        break;
    case 3:
        if (supported_key(code - 8))
            key_state(code - 8, down);
        break;
    case 4:
        if (down || (!code && !y))
            return;
        if (code) emit_input(mouse_fd, EV_REL, REL_X, (int16_t)code);
        if (y) emit_input(mouse_fd, EV_REL, REL_Y, (int16_t)y);
        emit_input(mouse_fd, EV_SYN, SYN_REPORT, 0);
        break;
    }
}

#endif

