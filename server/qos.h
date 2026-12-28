#pragma once

#include <linux/tcp.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

struct Qos {
    int target, maximum, kbps;
    int fps, rate, credit;
    int skipped, healthy, congested;
    uint64_t start, acked, cooldown;
    uint64_t best, recent, epoch, delay;
    uint64_t active_until, last_frame;
    uint64_t decoded, last_refresh;
    uint64_t pending[128];
    unsigned head, count;
};

// 每 250 ms 统计一次。持续拥塞时缩减预算，健康回执连续出现后再逐步恢复。
static int adapt(struct Qos *q, VencRcAttr *rc, uint64_t now, uint64_t total)
{
    uint64_t throughput = (total - q->acked) * 8000 / (now - q->start);
    int delivered = throughput > 200000 ? 200000 : (int)throughput;
    // 降帧后每帧可分配的字节数增加，相应留出一个帧周期的传输时间。
    int extra = q->delay ? (int)((q->delay - q->best) / 1000) : 0;
    extra -= 1000 / q->rate - 1000 / q->fps;
    if (extra < 0) extra = 0;
    int next = q->kbps;
    int blocked = q->skipped > q->rate / 10;
    if (extra > 25 || blocked || (extra >= 12 && q->skipped >= 2)) {
        q->healthy = 0;
        ++q->congested;
        if (now >= q->cooldown && (extra >= 100 || blocked || q->congested >= 2)) {
            next = q->kbps * (extra >= 100 ? 60 : 80) / 100;
            // 排空旧数据时，确认速度可能已经超过新目标，避免因旧回执连续降档。
            if (delivered && next > delivered * 85 / 100) next = delivered * 85 / 100;
            if (next < delivered * 70 / 100) next = delivered * 70 / 100;
            if (next > q->kbps) next = q->kbps;
            if (next < q->kbps / 2) next = q->kbps / 2;
            if (next < 128) next = 128;
            q->cooldown = now + 500000;
            q->congested = 0;
        }
    } else {
        q->congested = 0;
        if (q->delay && extra < 12 && now >= q->cooldown) ++q->healthy;
        else q->healthy = 0;
        if (q->healthy >= 3) {
            next += next / (next * 2 < q->target ? 4 : 8) + 75;
            if (next > q->target) next = q->target;
            q->healthy = 0;
        }
    }
    int rate = q->fps;
    if (next * 5 < q->target) rate = (q->fps + 3) / 4;
    else if (next * 2 < q->target) rate = (q->fps + 1) / 2;
    if (rate != q->rate) {
        int ret = VENC_SetFrameRate(0, rate);
        if (ret) return ret;
        q->rate = rate;
        q->credit = 0;
    }
    if (next != q->kbps) {
        rc->u32BitRate = next * 1000;
        rc->u32MaxBitRate = (uint64_t)q->maximum * next / q->target * 1000;
        int ret = VENC_SetRateControl(0, rc);
        if (ret) return ret;
        q->kbps = next;
        fprintf(stderr, "视频 %d kbps %d fps，确认 %d kbps，额外延迟 %d ms，积压跳帧 %d\n",
                next, rate, delivered, extra, q->skipped);
    }
    q->skipped = 0;
    q->delay = 0;
    q->start = now;
    q->acked = total;
    return 0;
}

// 只在提交给 VPU 之前跳帧，已编码的参考帧仍按顺序完整发送。
static int select_frame(struct Qos *q, VencRcAttr *rc, uint64_t now, int same)
{
    struct tcp_info info = {0};
    socklen_t size = sizeof info;
    if (!video_token && getsockopt(3, IPPROTO_TCP, TCP_INFO, &info, &size)) return -errno;
    if (!q->start) {
        q->epoch = now;
        q->start = now;
        q->acked = info.tcpi_bytes_acked;
    }
    if (now - q->epoch >= 750000) {
        // 保留最近一至两个窗口的最低延迟，使直连和中继切换后能重新建立基线。
        q->best = q->recent;
        q->recent = 0;
        q->epoch = now;
    }
    int idle = now > q->active_until;
    uint64_t active_until = now + (q->fps < 20 ? 2000000 / q->fps : 100000);
    if (!same) q->active_until = active_until;
    struct FrameReport report;
    int refresh = 0;
    while (recv(4, &report, sizeof report, MSG_DONTWAIT) == sizeof report) {
        uint64_t delay = report.delay;
        if (!delay) {
            q->active_until = active_until;
            continue;
        }
        if (video_token) {
            if (delay == UINT64_MAX) {
                if (now - q->last_refresh >= 250000) refresh = 1;
                continue;
            }
            if (!q->decoded) q->acked = report.decoded;
            q->decoded = report.decoded;
            while (q->count && q->pending[q->head] <= report.pts) {
                q->head = (q->head + 1) % 128;
                --q->count;
            }
        }
        // 同一窗口用最快的回执排除单个大帧的影响。
        if (!q->best || delay < q->best) q->best = delay;
        if (!q->recent || delay < q->recent) q->recent = delay;
        if (!q->delay || delay < q->delay) q->delay = delay;
    }
    if (now - q->start >= 250000) {
        int ret = adapt(q, rc, now, video_token ? q->decoded : info.tcpi_bytes_acked);
        if (ret) return ret;
    }
    if (refresh) {
        q->last_refresh = q->last_frame = now;
        q->count = 0;
        int ret = VENC_SetForceIDR(0);
        if (ret) return ret;
        fprintf(stderr, "UDP 请求关键帧\n");
        return 1;
    }
    if (now > q->active_until) {
        // 同一 FB 也能原地更新，每隔 250 ms 仍提交一次，兼顾音画校时。
        if (now - q->last_frame < 250000) return 0;
    } else {
        if (idle) q->credit = q->fps - q->rate;
        q->credit += q->rate;
        if (q->credit < q->fps) return 0;
        q->credit -= q->fps;
    }
    if (video_token) {
        // 只跟踪实际提交过的帧。降帧或静止期间的空档不算作等待回执的时间。
        if (q->count && now - q->last_frame < 180000 &&
            now > q->pending[q->head] + q->best + 40000) {
            ++q->skipped;
            return 0;
        }
        if (q->count == 128) {
            q->head = (q->head + 1) % 128;
            --q->count;
        }
        q->pending[(q->head + q->count++) % 128] = now;
        q->last_frame = now;
        return 1;
    }
    // 本地 TCP 可能已经把数据送入路由器的队列，同时限制未发送和未确认的字节数。
    int outstanding;
    if (ioctl(3, TIOCOUTQ, &outstanding)) return -errno;
    int margin = 2000000 / q->rate;
    if (margin > 80000) margin = 80000;
    if (margin < 25000) margin = 25000;
    // TCP 最低 RTT 可能仍来自旧路径，用近期回执下界和当前平滑 RTT 修正。
    uint64_t rtt = info.tcpi_min_rtt;
    if (info.tcpi_rtt > rtt && q->best > rtt + 15000) {
        rtt = q->best - 15000;
        if (rtt > info.tcpi_rtt) rtt = info.tcpi_rtt;
    }
    uint64_t flight = q->kbps * (rtt + margin) / 8000;
    flight += 2 * info.tcpi_snd_mss;
    if ((uint64_t)info.tcpi_notsent_bytes * 8 > (unsigned)q->kbps * 20 ||
        (uint64_t)outstanding > flight) {
        ++q->skipped;
        return 0;
    }
    q->last_frame = now;
    return 1;
}
