#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server-core.h>

// 只在 labwc 中加载本模块，保留会话原有的预加载库。
__attribute__((constructor)) static void restore_preload(void)
{
    const char *value = getenv("LD_PRELOAD");
    Dl_info info;
    if (!value || !dladdr(restore_preload, &info)) return;
    size_t n = strlen(info.dli_fname);
    if (strncmp(value, info.dli_fname, n)) return;
    if (value[n] == ':') setenv("LD_PRELOAD", value + n + 1, 1);
    else if (!value[n]) unsetenv("LD_PRELOAD");
}

// 同一应用可给多个窗口申请锁，labwc 的单座席同时只有一个活动锁。
struct pointer_lock {
    struct wl_list link;
    struct wl_client *client;
    uint32_t id;
    struct wl_listener surface_destroy;
};
static struct wl_list locks;
static struct pointer_lock *locked;
static int stream = -1;
static struct sockaddr_un address = {.sun_family = AF_UNIX};
static int server;
static struct wl_event_source *source;
static struct wl_protocol_logger *logger;

static void notify(void)
{
    unsigned char state = locked != NULL;
    if (stream >= 0 && send(stream, &state, 1, MSG_NOSIGNAL) != 1) {
        close(stream);
        stream = -1;
    }
}

static int connected(int fd, uint32_t mask, void *data)
{
    (void)mask;
    (void)data;
    int client = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (client >= 0) {
        if (stream >= 0) close(stream);
        stream = client;
        notify();
    }
    return 0;
}

static void remove_lock(struct wl_listener *listener, void *data)
{
    (void)data;
    struct pointer_lock *lock = wl_container_of(listener, lock, surface_destroy);
    if (lock == locked) {
        locked = NULL;
        notify();
    }
    wl_list_remove(&listener->link);
    wl_list_remove(&lock->link);
    free(lock);
}

static void observe(void *data, enum wl_protocol_logger_type direction,
                    const struct wl_protocol_logger_message *event)
{
    (void)data;
    if (event->message_opcode > 1) return;
    const char *name = wl_resource_get_class(event->resource);
    if (direction == WL_PROTOCOL_LOGGER_REQUEST && event->message_opcode == 1 &&
        !strcmp(name, "zwp_pointer_constraints_v1")) {
        // lock_pointer(new_id, surface, ...)。窗口或锁对象可先于对方销毁。
        struct pointer_lock *lock = calloc(1, sizeof *lock);
        if (!lock) return;
        lock->client = wl_resource_get_client(event->resource);
        lock->id = event->arguments[0].n;
        lock->surface_destroy.notify = remove_lock;
        struct wl_resource *surface = (struct wl_resource *)event->arguments[1].o;
        wl_resource_add_destroy_listener(surface, &lock->surface_destroy);
        wl_list_insert(&locks, &lock->link);
        return;
    }
    if (strcmp(name, "zwp_locked_pointer_v1")) return;
    struct pointer_lock *lock;
    wl_list_for_each(lock, &locks, link) {
        if (lock->client != wl_resource_get_client(event->resource) ||
            lock->id != wl_resource_get_id(event->resource)) continue;
        if (direction == WL_PROTOCOL_LOGGER_REQUEST) {
            if (event->message_opcode == 0) remove_lock(&lock->surface_destroy, NULL);
        } else if (event->message_opcode == 0 || locked == lock) {
            locked = event->message_opcode == 0 ? lock : NULL;
            notify();
        }
        return;
    }
}

static void finish(struct wl_listener *listener, void *data)
{
    (void)listener;
    (void)data;
    if (source) wl_event_source_remove(source);
    if (logger) wl_protocol_logger_destroy(logger);
    if (stream >= 0) close(stream);
    close(server);
    unlink(address.sun_path);
}

struct wl_display *wl_display_create(void)
{
    static struct wl_listener shutdown_listener = {.notify = finish};
    struct wl_display *(*create)(void) = dlsym(RTLD_NEXT, "wl_display_create");
    struct wl_display *display = create();
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!display || !dir) return display;
    int n = snprintf(address.sun_path, sizeof address.sun_path, "%s/k3-remote.pointer-%d", dir, getpid());
    if (n < 0 || (size_t)n >= sizeof address.sun_path) return display;
    server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (server < 0) return display;
    if (bind(server, (struct sockaddr *)&address, sizeof address)) {
        close(server);
        return display;
    }
    wl_list_init(&locks);
    logger = wl_display_add_protocol_logger(display, observe, NULL);
    source = wl_event_loop_add_fd(wl_display_get_event_loop(display), server, WL_EVENT_READABLE, connected, NULL);
    if (!logger || !source || listen(server, 1))
        finish(NULL, NULL);
    else
        wl_display_add_destroy_listener(display, &shutdown_listener);
    return display;
}
