#include <arpa/inet.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/sys_api.h>
#include <sys/vb_api.h>
#include <venc/venc_api.h>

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

static int encode(int width, int height, int fps)
{
    VideoFrameInfo frame = {.eFrameType = FRAME_TYPE_VENC, .eModId = MPP_ID_VENC};
    frame.stCommFrameInfo.u32Width = width;
    frame.stCommFrameInfo.u32Height = height;
    frame.stCommFrameInfo.u32Align = 16;
    frame.stCommFrameInfo.ePixelFormat = MPP_PIXEL_FORMAT_BGRA;
    frame.stVFrame.u32PlaneNum = 1;
    frame.stVFrame.u32PlaneStride[0] = width * 4;
    frame.stVFrame.u32PlaneSize[0] = frame.stVFrame.u32PlaneSizeValid[0] = width * height * 4;
    for (uint64_t i = 0;; ++i) {
        uint64_t timestamp;
        int fd = receive_frame(&timestamp);
        if (fd < 0) return fd == -1 ? 0 : -1;
        frame.u32Idx = i;
        frame.stVFrame.u64PTS = i * 1000000 / fps;
        frame.stVFrame.u32Fd[0] = fd;
        // 同步提交返回后，VPU 已结束对该 DMA-BUF 的借用。
        int ret = VENC_SendFrameSync(0, &frame);
        close(fd);
        if (ret) return ret;
        StreamBufferInfo packet = {0};
        ret = VENC_GetStream(0, &packet, 2000);
        if (ret) return ret;
        uint32_t length = htonl(packet.u32Size);
        int sent = send_all((const uint8_t *)&timestamp, sizeof timestamp, MSG_MORE) &&
                   send_all((const uint8_t *)&length, sizeof length, MSG_MORE) &&
                   send_all(packet.pu8Addr, packet.u32Size, 0);
        ret = VENC_ReleaseStream(0, &packet);
        if (ret || !sent) return ret;
    }
}

int main(int argc, char **argv)
{
    int width, height;
    if (argc != 3 || sscanf(argv[1], "%dx%d", &width, &height) != 2 ||
        width <= 0 || width > 1920 || height <= 0 || height > 1080) return 1;
    int fps = atoi(argv[2]);
    if (fps != 30 && fps != 60) return 1;
    signal(SIGPIPE, SIG_IGN);
    unsigned mbps = 5;
    if (width == 1280 && height == 720) mbps = fps == 30 ? 8 : 12;
    if (width == 1920 && height == 1080) mbps = fps == 30 ? 15 : 20;
    VencRcAttr rc = {
        .enRcMode = VENC_RC_MODE_CVBR,
        .u32BitRate = mbps * 1000000,
        .u32MaxBitRate = mbps * 2000000,
        .u32MinQp = 22,
        .u32MaxQp = 51
    };
    VencChnAttr attr = {
        .eCodecType = MPP_STREAM_CODEC_H264, .eInputPixelFormat = MPP_PIXEL_FORMAT_BGRA,
        .eFrameBufMode = VENC_FRAME_BUF_DMABUF_EXTERNAL,
        .u32Width = width, .u32Height = height, .u32Align = 16,
        .u32FrameRate = fps, .u32Gop = fps, .u32Bitrate = rc.u32BitRate, .eRcMode = rc.enRcMode,
        .u32MinQp = rc.u32MinQp, .u32MaxQp = rc.u32MaxQp
    };
    int ret = SYS_Init();
    if (ret) goto end;
    if ((ret = VB_Init())) goto sys;
    if ((ret = VENC_Init())) goto vb;
    if ((ret = VENC_CreateChn(0, &attr))) goto venc;
    if ((ret = VENC_EnableChn(0))) goto channel;
    ret = VENC_SetRateControl(0, &rc);
    if (!ret) ret = encode(width, height, fps);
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
