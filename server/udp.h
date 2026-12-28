#pragma once

#include "fec.h"

static uint64_t video_token;

static int send_datagrams(const StreamBufferInfo *packet)
{
    static uint32_t number;
    static int started;
    if (!started) {
        number = (uint32_t)packet->u64PTS;
        started = 1;
    }
    struct __attribute__((packed)) {
        uint64_t token, timestamp;
        uint32_t size, number;
        uint16_t group;
        uint8_t index, key;
    } header = {
        .token = htobe64(video_token), .timestamp = htobe64(packet->u64PTS),
        .size = htonl(packet->u32Size), .number = htonl(number++), .key = !!packet->bKeyFrame
    };
    _Static_assert(sizeof header == 28, "UDP 视频头长度错误");
    struct iovec io[2] = {{&header, sizeof header}, {0}};
    struct msghdr msg = {.msg_iov = io, .msg_iovlen = 2};
    uint8_t parity[K3_FEC_BYTES * 2];
    const unsigned group_size = K3_FEC_BYTES * K3_FEC_DATA;
    for (unsigned pos = 0; pos < packet->u32Size; pos += group_size) {
        unsigned bytes = packet->u32Size - pos;
        if (bytes > group_size) bytes = group_size;
        const uint8_t *data = packet->pu8Addr + pos;
        unsigned blocks = fec_blocks(bytes);
        unsigned checks = fec_encode(data, bytes, parity);
        header.group = htons(pos / group_size);
        for (unsigned i = 0; i < blocks + checks; ++i) {
            header.index = i;
            if (i < blocks) {
                io[1].iov_base = (void *)(data + i * K3_FEC_BYTES);
                io[1].iov_len = bytes - i * K3_FEC_BYTES;
                if (io[1].iov_len > K3_FEC_BYTES) io[1].iov_len = K3_FEC_BYTES;
            } else {
                io[1].iov_base = parity + (i - blocks) * K3_FEC_BYTES;
                io[1].iov_len = blocks == 1 ? bytes : K3_FEC_BYTES;
            }
            ssize_t n;
            do {
                n = sendmsg(5, &msg, MSG_NOSIGNAL);
            } while (n < 0 && errno == EINTR);
            if (n < 0) return -errno;
        }
    }
    return 1;
}
