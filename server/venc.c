#include <arpa/inet.h>
#include <endian.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/sys_api.h>
#include <sys/vb_api.h>
#include <venc/venc_api.h>
#include "mode.h"
#include "udp.h"
#include "qos.h"

static atomic_int finished;

static int receive_frame(uint64_t *timestamp)
{
    struct iovec data = {timestamp, sizeof *timestamp};
    union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(int))]; } control;
    struct msghdr msg = {
        .msg_iov = &data, .msg_iovlen = 1,
        .msg_control = control.bytes, .msg_controllen = sizeof(control)
    };
    ssize_t n;
    do {
        n = recvmsg(STDIN_FILENO, &msg, MSG_CMSG_CLOEXEC);
    } while (n < 0 && errno == EINTR);
    if (n == 0 || (n < 0 && errno == ECONNRESET)) return -1;
    if (n < 0) {
        perror("recvmsg");
        return -2;
    }
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    if (n != sizeof *timestamp || !c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
        c->cmsg_len != CMSG_LEN(sizeof(int)) || (msg.msg_flags & MSG_CTRUNC)) {
        fprintf(stderr, "未收到有效的 DMA-BUF 描述符\n");
        return -2;
    }
    int fd;
    memcpy(&fd, CMSG_DATA(c), sizeof(fd));
    return fd;
}

static int send_all(const uint8_t *data, size_t size, int flags)
{
    while (size) {
        ssize_t n = send(3, data, size, flags);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        size -= n;
    }
    return 1;
}

struct Partitions {
    uint8_t *data;
    uint64_t pts;
    uint32_t size, count, per_frame;
};

static int send_packet(struct Partitions *parts, const StreamBufferInfo *packet)
{
    if (parts->pts != packet->u64PTS) {
        parts->pts = packet->u64PTS;
        parts->size = parts->count = 0;
    }
    if (!packet->u32Size || packet->u32Size > K3_MAX_FRAME_BYTES - parts->size)
        return -EMSGSIZE;
    if (video_token) return send_datagrams(packet);
    if (packet->eCodecType == MPP_STREAM_CODEC_VP8 || packet->eCodecType == MPP_STREAM_CODEC_VP9) {
        // MPP 只在关键帧的末片标记 bKeyFrame。用首个关键帧确定本通道的分片数。
        ++parts->count;
        if (!parts->per_frame && packet->bKeyFrame) parts->per_frame = parts->count;
        if (parts->count != parts->per_frame) {
            if (!parts->data) parts->data = malloc(K3_MAX_FRAME_BYTES);
            if (!parts->data) return -ENOMEM;
            memcpy(parts->data + parts->size, packet->pu8Addr, packet->u32Size);
            parts->size += packet->u32Size;
            return 1;
        }
    }
    uint64_t timestamp = htobe64(packet->u64PTS);
    uint32_t length = htonl(parts->size + packet->u32Size);
    return send_all((const uint8_t *)&timestamp, sizeof timestamp, MSG_MORE) &&
           send_all((const uint8_t *)&length, sizeof length, MSG_MORE) &&
           send_all(parts->data, parts->size, MSG_MORE) &&
           send_all(packet->pu8Addr, packet->u32Size, 0);
}

static void *send_stream(void *arg)
{
    int *result = arg;
    struct Partitions parts = {0};
    while (!finished) {
        StreamBufferInfo packet = {0};
        int ret = VENC_GetStream(0, &packet, 100);
        if (ret == ERR_VENC_NO_STREAM || ret == ERR_VENC_TIMEOUT) continue;
        if (ret) {
            *result = ret;
            break;
        }
        int sent = send_packet(&parts, &packet);
        *result = VENC_ReleaseStream(0, &packet);
        if (sent < 0) *result = sent;
        if (*result || !sent) break;
    }
    free(parts.data);
    shutdown(STDIN_FILENO, SHUT_RD);
    return NULL;
}

static int encode(int width, int height, int fps, VencRcAttr *wan)
{
    struct Qos qos = {.rate = fps, .fps = fps};
    if (wan) {
        qos.target = qos.kbps = wan->u32BitRate / 1000;
        qos.maximum = wan->u32MaxBitRate / 1000;
    }
    VideoFrameInfo frame = {.eFrameType = FRAME_TYPE_VENC, .eModId = MPP_ID_VENC};
    frame.stCommFrameInfo.u32Width = width;
    frame.stCommFrameInfo.u32Height = height;
    frame.stCommFrameInfo.u32Align = 4;
    frame.stCommFrameInfo.ePixelFormat = MPP_PIXEL_FORMAT_BGRA;
    frame.stVFrame.u32PlaneNum = 1;
    frame.stVFrame.u32PlaneStride[0] = width * 4;
    frame.stVFrame.u32PlaneSize[0] = frame.stVFrame.u32PlaneSizeValid[0] = width * height * 4;
    // 输入缓冲区用完后就可以提交下一帧，取流线程按 VPU 返回的 PTS 发送。
    pthread_t sender;
    int status = 0;
    int ret = pthread_create(&sender, NULL, send_stream, &status);
    if (ret) return ret;
    for (uint64_t i = 0;;) {
        uint64_t captured;
        int fd = receive_frame(&captured);
        if (fd < 0) {
            ret = fd == -1 ? 0 : -1;
            break;
        }
        captured = be64toh(captured);
        frame.stVFrame.u64PTS = captured & ~K3_SAME_FB;
        if (wan) {
            ret = select_frame(&qos, wan, frame.stVFrame.u64PTS, !!(captured & K3_SAME_FB));
            if (ret <= 0) {
                close(fd);
                if (ret < 0) break;
                continue;
            }
        }
        frame.u32Idx = i++;
        frame.stVFrame.u32Fd[0] = fd;
        // 同步提交返回后，VPU 已结束对该 DMA-BUF 的借用。
        ret = VENC_SendFrameSync(0, &frame);
        close(fd);
        if (ret) break;
    }
    finished = 1;
    pthread_join(sender, NULL);
    return ret ? ret : status;
}

int main(int argc, char **argv)
{
    static const MppStreamCodecType codecs[] = {
        [K3_H264] = MPP_STREAM_CODEC_H264, [K3_HEVC] = MPP_STREAM_CODEC_H265,
        [K3_VP8] = MPP_STREAM_CODEC_VP8, [K3_VP9] = MPP_STREAM_CODEC_VP9,
        [K3_MJPEG] = MPP_STREAM_CODEC_MJPEG
    };
    int width, height, fps;
    if ((argc != 4 && argc != 6 && argc != 7) || !parse_mode(argv[1], argv[2], &width, &height, &fps)) return 1;
    enum VideoCodec codec = parse_codec(argv[3]);
    if (!valid_codec(codec, width, height)) return 1;
    signal(SIGPIPE, SIG_IGN);
    // 以 1080p60 的 20 Mbps 为基准，按像素数和帧率调整，给小画面保留码率下限。
    unsigned mbps = (uint64_t)width * height * (fps + 60) * 20 / (1920 * 1080 * 120);
    unsigned minimum = (fps + 30) * 4 / 30;
    if (mbps < minimum) mbps = minimum;
    VencRcAttr rc = {
        .enRcMode = VENC_RC_MODE_CVBR,
        .u32BitRate = mbps * 1000000,
        .u32MaxBitRate = mbps * 2000000
    };
    if (argc >= 6) {
        int target, maximum;
        if (codec == K3_MJPEG ||
            !parse_wan_rates(width, height, fps, argv[4], argv[5], &target, &maximum)) return 1;
        rc.u32BitRate = target * 1000;
        rc.u32MaxBitRate = maximum * 1000;
        fprintf(stderr, "广域网视频目标 %d kbps，上限 %d kbps\n", target, maximum);
    }
    if (argc == 7) {
        if ((codec != K3_H264 && codec != K3_HEVC) || strlen(argv[6]) != 16 ||
            strspn(argv[6], "0123456789abcdef") != 16) return 1;
        video_token = strtoull(argv[6], NULL, 16);
        if (!video_token) return 1;
    }
    if (codec == K3_H264 || codec == K3_HEVC) {
        rc.u32MinQp = 22;
        rc.u32MaxQp = 51;
    }
    VencChnAttr attr = {
        .eCodecType = codecs[codec], .eInputPixelFormat = MPP_PIXEL_FORMAT_BGRA,
        .eFrameBufMode = VENC_FRAME_BUF_DMABUF_EXTERNAL,
        .u32Width = width, .u32Height = height, .u32Align = 4,
        .u32FrameRate = fps, .eRcMode = VENC_RC_MODE_FIXQP
    };
    if (codec != K3_MJPEG) {
        // 可靠视频流减少周期性大帧，创建通道时仍立即产生首个关键帧。
        attr.u32Gop = argc == 6 ? (fps > 60 ? 240 : 4 * fps) : fps;
        attr.u32Bitrate = rc.u32BitRate;
        attr.eRcMode = rc.enRcMode;
        attr.u32MinQp = rc.u32MinQp;
        attr.u32MaxQp = rc.u32MaxQp;
    }
    int ret = SYS_Init();
    if (ret) goto end;
    if ((ret = VB_Init())) goto sys;
    if ((ret = VENC_Init())) goto vb;
    if ((ret = VENC_CreateChn(0, &attr))) goto venc;
    if ((ret = VENC_EnableChn(0))) goto channel;
    if (codec != K3_MJPEG) ret = VENC_SetRateControl(0, &rc);
    if (!ret) ret = encode(width, height, fps, argc >= 6 ? &rc : NULL);
    VENC_DisableChn(0);
channel:
    VENC_DestroyChn(0);
venc:
    VENC_Exit();
vb:
    VB_Exit();
sys:
    SYS_Exit();
end:
    if (ret) fprintf(stderr, "图形串流失败，错误码 %d\n", ret);
    return ret != 0;
}
