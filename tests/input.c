#include <assert.h>
#include <linux/uinput.h>
#include <stdarg.h>
#include <sys/ioctl.h>

// 用管道接收实际写出的事件，跳过需要 /dev/uinput 权限的设备配置。
static int axes;
static int test_ioctl(int fd, unsigned long request, ...)
{
    (void)fd;
    if (request == UI_SET_RELBIT) {
        va_list args;
        va_start(args, request);
        axes |= 1 << va_arg(args, int);
        va_end(args);
    }
    return 0;
}

#define ioctl test_ioctl
#include "../server/input.h"
#undef ioctl

static void expect(int fd, int type, int code, int value)
{
    struct input_event ev;
    assert(read(fd, &ev, sizeof ev) == sizeof ev);
    assert(ev.type == type && ev.code == code && ev.value == value);
}

int main(void)
{
    int mouse[2], keyboard[2];
    assert(!pipe(mouse) && !pipe(keyboard));
    mouse_fd = mouse[1];
    keyboard_fd = keyboard[1];
    assert(!input_open());
    assert(axes == ((1 << REL_X) | (1 << REL_Y) | (1 << REL_WHEEL)));
    remote_w = desktop_w = 1920;
    remote_h = desktop_h = 1080;
    const unsigned char packets[][8] = {
        {4, 1, 0, 1}, {4, 0}, {4, 0, 0x80, 0, 0x7f, 0xff},
        {2, 1, 0, 1}, {4, 0, 0xff, 0xff}, {4, 0, 0, 0, 0, 3},
        {2, 1, 0, 4}, {1, 0, 0, 0, 0, 0},
    };
    for (unsigned i = 0; i < sizeof packets / sizeof packets[0]; ++i)
        input_event(packets[i], 1920, 1080);
    input_close();

    expect(mouse[0], EV_REL, REL_X, -32768);
    expect(mouse[0], EV_REL, REL_Y, 32767);
    expect(mouse[0], EV_SYN, SYN_REPORT, 0);
    expect(mouse[0], EV_KEY, BTN_LEFT, 1);
    expect(mouse[0], EV_SYN, SYN_REPORT, 0);
    expect(mouse[0], EV_REL, REL_X, -1);
    expect(mouse[0], EV_SYN, SYN_REPORT, 0);
    expect(mouse[0], EV_REL, REL_Y, 3);
    expect(mouse[0], EV_SYN, SYN_REPORT, 0);
    expect(mouse[0], EV_REL, REL_WHEEL, 1);
    expect(mouse[0], EV_SYN, SYN_REPORT, 0);
    expect(mouse[0], EV_ABS, ABS_X, 17);
    expect(mouse[0], EV_ABS, ABS_Y, 30);
    expect(mouse[0], EV_SYN, SYN_REPORT, 0);
    expect(mouse[0], EV_KEY, BTN_LEFT, 0);
    expect(mouse[0], EV_SYN, SYN_REPORT, 0);
    char byte;
    assert(!read(mouse[0], &byte, 1) && !read(keyboard[0], &byte, 1));
    close(mouse[0]);
    close(keyboard[0]);
    return 0;
}
