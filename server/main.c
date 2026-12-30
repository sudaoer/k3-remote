#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "input.h"
#include "mode.h"

static int width, height, fps;
static const char *resolution, *rate, *codec;
static const char *target_kbps, *max_kbps;
static int udp_video;

static volatile sig_atomic_t stopping;

static void stop(int sig)
{
    (void)sig;
    stopping = 1;
}

static void stream(int fd, int layout, int audio, int udp, int mouse, const char *token)
{
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) || getppid() == 1 ||
        dup2(fd, STDOUT_FILENO) < 0 || dup2(layout, 3) < 0 || dup2(audio, 4) < 0 ||
        (udp >= 0 && dup2(udp, 5) < 0) || dup2(mouse, 6) < 0)
        _exit(1);
    execlp("python3", "python3", "capture.py", resolution, rate, codec,
           target_kbps, max_kbps, token, (char *)NULL);
    perror("capture.py");
    _exit(1);
}

static uint64_t now_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000ULL + now.tv_nsec / 1000;
}

static int open_udp(int fd, int udp, char token[17])
{
    struct sockaddr_in local, client, source;
    socklen_t size = sizeof local;
    uint64_t nonce, echo;
    if (getsockname(fd, (struct sockaddr *)&local, &size) ||
        getpeername(fd, (struct sockaddr *)&client, &size) ||
        bind(udp, (struct sockaddr *)&local, sizeof local) ||
        getrandom(&nonce, sizeof nonce, 0) != sizeof nonce || !nonce ||
        send(fd, &nonce, sizeof nonce, MSG_NOSIGNAL) != sizeof nonce) return 0;
    // 用 TCP 握手里的随机数确认本次会话的 UDP 源端口。
    struct pollfd pending = {.fd = udp, .events = POLLIN};
    uint64_t deadline = now_us() + 4000000;
    while (!stopping && now_us() < deadline) {
        if (poll(&pending, 1, 100) <= 0) continue;
        if (recvfrom(udp, &echo, sizeof echo, MSG_TRUNC, (struct sockaddr *)&source, &size) != sizeof echo ||
            echo != nonce || source.sin_addr.s_addr != client.sin_addr.s_addr) continue;
        snprintf(token, 17, "%016llx", (unsigned long long)be64toh(nonce));
        return !connect(udp, (struct sockaddr *)&source, sizeof source);
    }
    return 0;
}

static void session(int fd, int audio, int udp)
{
    unsigned char header[18] = {'K','3','R',udp_video ? '6' : target_kbps ? '5' : '4', width >> 8, width & 255,
                                height >> 8, height & 255, fps, parse_codec(codec)};
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(audio, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    uint64_t timestamp = htobe64(now_us());
    memcpy(header + 10, &timestamp, sizeof timestamp);
    if (send(fd, header, sizeof header, MSG_NOSIGNAL) != sizeof header)
        return;
    char token[17];
    if (udp_video && !open_udp(fd, udp, token)) {
        fprintf(stderr, "无法建立 UDP 视频通道。\n");
        return;
    }
    int layout[2], mouse[2];
    // 正向接收桌面布局，反向向编码器传递解码反馈。
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, layout))
        return;
    // 布局通道的反向数据由编码器读取，鼠标模式单独交给采集进程。
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, mouse)) {
        close(layout[0]);
        close(layout[1]);
        return;
    }
    pid_t encoder = fork();
    if (!encoder)
        stream(fd, layout[1], audio, udp, mouse[1], udp_video ? token : NULL);
    close(layout[1]);
    close(mouse[1]);
    if (encoder < 0) {
        close(mouse[0]);
        close(layout[0]);
        perror("fork");
        return;
    }
    struct pollfd client[] = {{fd, POLLIN, 0}, {layout[0], POLLIN, 0},
                              {target_kbps ? audio : -1, POLLIN, 0}};
    unsigned char packet[8];
    uint64_t feedback[2];
    size_t report_size = udp_video ? 16 : 8;
    uint64_t last_feedback = now_us(), last_input = 0;
    size_t used = 0, received = 0;
    int mapped = 0, relative = !target_kbps;
    while (!stopping && waitpid(encoder, NULL, WNOHANG) == 0) {
        if (target_kbps && now_us() - last_feedback > 12000000) {
            fprintf(stderr, "解码回执超时，关闭广域网会话。\n");
            break;
        }
        int ready = poll(client, 3, 250);
        if (!ready)
            continue;
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready < 0 || (client[1].revents & (POLLERR | POLLHUP)))
            break;
        if (client[1].revents & POLLIN) {
            char line[128] = {0};
            ssize_t length = read(layout[0], line, sizeof line - 1);
            if (length <= 0 ||
                sscanf(line, "%d%d%d%d%d%d", &offset_x, &offset_y, &remote_w, &remote_h,
                       &desktop_w, &desktop_h) != 6 ||
                remote_w <= 0 || remote_h <= 0 || offset_x < 0 || offset_y < 0 ||
                desktop_w < remote_w || desktop_h < remote_h ||
                offset_x > desktop_w - remote_w || offset_y > desktop_h - remote_h)
                break;
            mapped = 1;
        }
        if (client[2].revents) {
            ssize_t n = recv(audio, (char *)feedback + received, report_size - received, 0);
            if (n <= 0) break;
            received += n;
            if (received == report_size) {
                uint64_t now = now_us();
                struct FrameReport report = {
                    .pts = be64toh(feedback[0]),
                    .decoded = udp_video ? be64toh(feedback[1]) : 0
                };
                int refresh = udp_video && !report.pts;
                report.delay = refresh ? UINT64_MAX : now - report.pts;
                if (refresh || report.delay < 12000000) {
                    last_feedback = now;
                    send(layout[0], &report, sizeof report, MSG_DONTWAIT | MSG_NOSIGNAL);
                }
                received = 0;
            }
        }
        if (!client[0].revents)
            continue;
        ssize_t n = recv(fd, packet + used, sizeof packet - used, 0);
        if (n <= 0)
            break;
        used += n;
        if (used == sizeof packet) {
            if (packet[0] == 5) {
                if (packet[1] <= 1 && packet[1] != relative) {
                    relative = packet[1];
                    if (send(mouse[0], packet + 1, 1, MSG_DONTWAIT | MSG_NOSIGNAL) != 1)
                        break;
                }
            } else if (mapped) {
                input_event(packet, width, height);
                if (target_kbps && now_us() - last_input >= 50000) {
                    struct FrameReport activity = {0};
                    send(layout[0], &activity, sizeof activity, MSG_DONTWAIT | MSG_NOSIGNAL);
                    last_input = now_us();
                }
            }
            used = 0;
        }
    }
    input_release();
    close(mouse[0]);
    shutdown(fd, SHUT_RDWR);
    shutdown(audio, SHUT_RDWR);
    if (waitpid(encoder, NULL, WNOHANG) == 0) {
        kill(encoder, SIGTERM);
        while (waitpid(encoder, NULL, 0) < 0 && errno == EINTR) {}
    }
    close(layout[0]);
}

int main(int argc, char **argv)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(5733)};
    if ((argc != 2 && argc != 4 && argc != 5 && argc != 8) ||
        inet_pton(AF_INET, argv[1], &addr.sin_addr) != 1 ||
        !addr.sin_addr.s_addr) {
        fprintf(stderr, "请指定板端 IPv4 地址\n");
        return 1;
    }
    resolution = argc >= 4 ? argv[2] : "1280x720";
    rate = argc >= 4 ? argv[3] : "30";
    codec = argc >= 5 ? argv[4] : "h264";
    if (!parse_mode(resolution, rate, &width, &height, &fps)) {
        fprintf(stderr, "无效的串流模式 %s@%s，请检查宽高、帧率和每秒像素数。\n", resolution, rate);
        return 1;
    }
    if (!valid_codec(parse_codec(codec), width, height)) {
        fprintf(stderr, "不支持编码 %s 或该编码不支持分辨率 %s。\n", codec, resolution);
        return 1;
    }
    if (argc == 8) {
        int target, maximum;
        udp_video = !strcmp(argv[5], "udp");
        if ((!udp_video && strcmp(argv[5], "wan")) || parse_codec(codec) == K3_MJPEG ||
            (udp_video && parse_codec(codec) != K3_H264 && parse_codec(codec) != K3_HEVC) ||
            !parse_wan_rates(width, height, fps, argv[6], argv[7], &target, &maximum)) {
            fprintf(stderr, "无效的广域网编码或码率设置。\n");
            return 1;
        }
        target_kbps = argv[6];
        max_kbps = argv[7];
    }
    int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    if (listener < 0 ||
        setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) ||
        bind(listener, (struct sockaddr *)&addr, sizeof addr) || listen(listener, 1)) {
        perror("TCP");
        return 1;
    }
    struct sigaction sa = {.sa_handler = stop};
    sigaction(SIGTERM, &sa, NULL);
    if (input_open()) {
        perror("uinput");
        return 1;
    }
    while (!stopping) {
        struct sockaddr_in peer, other;
        socklen_t size = sizeof peer;
        struct pollfd pending = { .fd = listener, .events = POLLIN };
        if (target_kbps && poll(&pending, 1, 20000) <= 0) break;
        int fd = accept4(listener, (struct sockaddr *)&peer, &size, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            return 1;
        }
        if (poll(&pending, 1, target_kbps ? 10000 : 3000) > 0) {
            int audio = accept4(listener, (struct sockaddr *)&other, &size, SOCK_CLOEXEC);
            if (audio >= 0) {
                if (peer.sin_addr.s_addr == other.sin_addr.s_addr) {
                    int udp = udp_video ? socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0) : -1;
                    if (!udp_video || udp >= 0) session(fd, audio, udp);
                    if (udp >= 0) close(udp);
                    if (target_kbps) stopping = 1;
                }
                close(audio);
            }
        }
        close(fd);
    }
    input_close();
    return 0;
}
