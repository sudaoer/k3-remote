#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server-core.h>

// 运行时加载 k3-pointer.so，用私有 Wayland 服务发送真实的资源事件。
static const struct wl_message events[] = {{"locked", "", NULL}, {"unlocked", "", NULL}};
static const struct wl_message destroy = {"destroy", "", NULL};
static const struct wl_interface lock = {"zwp_locked_pointer_v1", 1, 1, &destroy, 2, events};
static const struct wl_interface confine = {"zwp_confined_pointer_v1", 1, 0, NULL, 2, events};
static const struct wl_interface surface = {"wl_surface", 1, 0, NULL, 0, NULL};
static const struct wl_interface *args[] = {&lock, &surface};
static const struct wl_message requests[] = {{"destroy", "", NULL}, {"lock_pointer", "no", args}};
static const struct wl_interface constraints = {"zwp_pointer_constraints_v1", 1, 2, requests, 0, NULL};

static void release(struct wl_client *client, struct wl_resource *resource)
{
    (void)client;
    wl_resource_destroy(resource);
}

static void acquire(struct wl_client *client, struct wl_resource *manager, uint32_t id,
                    struct wl_resource *window)
{
    (void)manager;
    (void)window;
    static const void *methods[] = {release};
    struct wl_resource *resource = wl_resource_create(client, &lock, 1, id);
    assert(resource);
    wl_resource_set_implementation(resource, methods, NULL, NULL);
}

static struct wl_resource *request(struct wl_client *client, int fd, uint32_t id, uint32_t window)
{
    struct wl_display *display = wl_client_get_display(client);
    uint32_t packet[] = {2, (16 << 16) | 1, id, window};
    assert(write(fd, packet, sizeof packet) == sizeof packet);
    assert(!wl_event_loop_dispatch(wl_display_get_event_loop(display), 1000));
    struct wl_resource *resource = wl_client_get_object(client, id);
    assert(resource);
    return resource;
}

static void expect(int fd, int state)
{
    unsigned char value;
    ssize_t n = recv(fd, &value, 1, MSG_DONTWAIT);
    if (state < 0) assert(n == -1 && errno == EAGAIN);
    else assert(n == 1 && value == state);
}

int main(void)
{
    char dir[] = "/tmp/k3-pointer-XXXXXX";
    assert(mkdtemp(dir) && !setenv("XDG_RUNTIME_DIR", dir, 1));
    struct wl_display *display = wl_display_create();
    assert(display);
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    snprintf(address.sun_path, sizeof address.sun_path, "%s/k3-remote.pointer-%d", dir, getpid());
    int peer[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, peer));
    struct wl_client *client = wl_client_create(display, peer[0]);
    assert(client);
    struct wl_resource *area = wl_resource_create(client, &confine, 1, 0);
    struct wl_resource *manager = wl_resource_create(client, &constraints, 1, 2);
    struct wl_resource *window = wl_resource_create(client, &surface, 1, 3);
    static const void *methods[] = {NULL, acquire};
    assert(area && manager && window);
    wl_resource_set_implementation(manager, methods, NULL, NULL);
    struct wl_resource *pointer = request(client, peer[1], 4, 3);
    for (int pass = 0; pass < 2; ++pass) {
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        assert(fd >= 0 && !connect(fd, (struct sockaddr *)&address, sizeof address));
        assert(!wl_event_loop_dispatch(wl_display_get_event_loop(display), 1000));
        expect(fd, pass);
        wl_resource_post_event(area, 0);
        expect(fd, -1);
        if (!pass) {
            wl_resource_post_event(pointer, 0);
            expect(fd, 1);
            wl_resource_post_event(pointer, 1);
            expect(fd, 0);
            wl_resource_post_event(pointer, 0);
            expect(fd, 1);
        } else {
            uint32_t packet[] = {4, 8 << 16};
            assert(write(peer[1], packet, sizeof packet) == sizeof packet);
            assert(!wl_event_loop_dispatch(wl_display_get_event_loop(display), 1000));
            expect(fd, 0);
            pointer = request(client, peer[1], 5, 3);
            wl_resource_post_event(pointer, 0);
            expect(fd, 1);
            wl_resource_destroy(window);
            expect(fd, 0);
            assert(wl_resource_create(client, &surface, 1, 6));
            pointer = request(client, peer[1], 7, 6);
            wl_resource_post_event(pointer, 0);
            expect(fd, 1);
            wl_client_destroy(client);
            expect(fd, 0);
        }
        close(fd);
    }
    close(peer[1]);
    wl_display_destroy(display);
    assert(!rmdir(dir));
}
