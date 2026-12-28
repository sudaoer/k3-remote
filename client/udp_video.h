#pragma once

#include <map>
#include "../server/fec.h"

class UdpVideo {
    static constexpr unsigned header = 28, groupSize = K3_FEC_DATA * K3_FEC_BYTES;

    struct Group {
        unsigned mask{};
        uint8_t parity[2 * K3_FEC_BYTES];
    };
    struct Frame {
        uint32_t number;
        bool key;
        int64_t first, last;
        std::vector<uint8_t> data;
        std::vector<Group> groups;
        size_t missing;

        Frame(uint32_t n, bool k, int64_t now, unsigned size) :
            number(n), key(k), first(now), last(now), data(size),
            groups((size + groupSize - 1) / groupSize), missing(groups.size()) {}
    };

    std::map<int64_t, Frame> pending;
    int64_t lastPts = -1, nextRefresh{};
    uint32_t expected{};
    bool synced{}, lost{};

    static uint64_t field(const uint8_t *p, int n) {
        uint64_t v = 0;
        while (n--) v = v * 256 + *p++;
        return v;
    }

    void discard() {
        lastPts = pending.begin()->first;
        pending.erase(pending.begin());
        synced = false;
        lost = true;
    }

    void accept(const uint8_t *p, unsigned size, uint64_t token, int64_t now) {
        if (size <= header || field(p, 8) != token) return;
        int64_t pts = int64_t(field(p + 8, 8));
        if (!pts) {
            queueAudio(p + 16, size - 16);
            return;
        }
        unsigned bytes = unsigned(field(p + 16, 4)), number = unsigned(field(p + 20, 4));
        unsigned group = unsigned(field(p + 24, 2)), index = p[26], offset = group * groupSize;
        if (pts <= lastPts || bytes > K3_MAX_FRAME_BYTES || offset >= bytes || p[27] > 1) return;
        unsigned length = std::min(groupSize, bytes - offset);
        unsigned n = fec_blocks(length);
        if (index >= n + (n == 1 ? 1 : 2)) return;
        unsigned block = n == 1 ? length : index == n - 1 ? length - index * K3_FEC_BYTES : K3_FEC_BYTES;
        if (size != header + block) return;

        if (pending.size() == 3 && !pending.contains(pts)) {
            if (pts < pending.begin()->first) return;
            discard();
        }
        Frame &f = pending.try_emplace(pts, number, p[27] != 0, now, bytes).first->second;
        if (f.number != number || f.key != bool(p[27]) || f.data.size() != bytes) return;
        Group &g = f.groups[group];
        unsigned all = (1u << n) - 1;
        if (g.mask == all || (g.mask & (1u << index))) return;
        uint8_t *data = f.data.data() + offset;
        uint8_t *dst = index < n ? data + index * K3_FEC_BYTES : g.parity + (index - n) * K3_FEC_BYTES;
        memcpy(dst, p + header, block);
        f.last = now;
        g.mask |= 1u << index;
        if (g.mask == all || (g.mask > all && fec_recover(data, length, g.parity, g.mask))) {
            g.mask = all;
            --f.missing;
        }
    }

public:
    bool read(SOCKET socket, uint64_t token, AVPacket *packet, bool (*refresh)()) {
        const int64_t start = nowUs();
        while (!closing && (!startupCancel || !*startupCancel)) {
            const auto now = nowUs();
            if (now - start >= 10000000) return false;
            int64_t wake = now + 40000;
            if (!pending.empty()) {
                // 关键帧可以直接越过丢失的参考帧。按采集时间排序也允许切换终端时帧号重新计数。
                auto it = pending.begin();
                for (auto i = it; i != pending.end(); ++i)
                    if (i->second.key && !i->second.missing) it = i;
                auto &f = it->second;
                bool gap = !f.key && (!synced || f.number != expected);
                if (!gap && !f.missing) {
                    if (av_new_packet(packet, int(f.data.size())) < 0) return false;
                    memcpy(packet->data, f.data.data(), f.data.size());
                    packet->pts = lastPts = it->first;
                    if (f.key) packet->flags |= AV_PKT_FLAG_KEY;
                    expected = f.number + 1;
                    synced = true;
                    lost = false;
                    pending.erase(pending.begin(), std::next(it));
                    return true;
                }
                // 缺序时短暂允许乱序。最后一帧即使没有后继，也按最后一个有效分片计时。
                int64_t expires = gap ? f.first + 15000 : f.last + 50000;
                auto after = std::next(it);
                if (after != pending.end()) expires = std::min(expires, after->second.first + 15000);
                if (now >= expires) {
                    discard();
                    continue;
                }
                wake = std::min(wake, expires);
            }
            if (now >= nextRefresh && (lost || now - start >= 1500000) &&
                std::none_of(pending.begin(), pending.end(), [](const auto &p) { return p.second.key; })) {
                if (!refresh()) return false;
                nextRefresh = now + (lost ? 250000 : 1000000);
            }
            WSAPOLLFD fd{socket, POLLRDNORM, 0};
            int ready = WSAPoll(&fd, 1, int((wake - now + 999) / 1000));
            if (!ready) continue;
            if (ready < 0 || !(fd.revents & POLLRDNORM)) return false;
            uint8_t data[header + K3_FEC_BYTES];
            int n = recv(socket, reinterpret_cast<char *>(data), sizeof data, 0);
            if (n < 0) {
                int e = WSAGetLastError();
                if (e == WSAEMSGSIZE || e == WSAEWOULDBLOCK) continue;
                return false;
            }
            accept(data, n, token, nowUs());
        }
        return false;
    }
};
