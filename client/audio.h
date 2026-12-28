#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

struct AudioPacket {
    uint64_t timestamp, sent;
    BYTE data[240 * 4];

    int length() const { return data[0] * 256 + data[1]; }
};
static_assert(sizeof(AudioPacket) == 976);

static void receiveCursors(SOCKET socket) {
    AudioPacket header;
    while (receiveAll(socket, &header, 18)) {
        if (header.timestamp || header.length() || !receiveCursor(socket, _byteswap_uint64(header.sent)))
            return;
    }
}

static struct {
    struct Item { AudioPacket packet; int64_t arrival; };
    std::mutex lock;
    std::condition_variable ready;
    std::deque<Item> pending;
    std::optional<uint32_t> last;
} udpAudio;

static void resetAudioQueue() {
    std::lock_guard guard(udpAudio.lock);
    udpAudio.pending.clear();
    udpAudio.last.reset();
}

static void queueAudio(const uint8_t *data, unsigned size) {
    if (size < 4) return;
    uint32_t number;
    memcpy(&number, data, 4);
    number = ntohl(number);
    data += 4;
    size -= 4;
    auto bytes = [](const uint8_t *p, unsigned n) -> unsigned {
        if (n < 18) return 0;
        unsigned length = p[16] * 256 + p[17];
        return length && length <= 550 && length + 18 <= n ? length + 18 : 0;
    };
    unsigned current = bytes(data, size);
    if (!current || bytes(data + current, size - current) != size - current) return;
    const auto arrival = nowUs();
    std::lock_guard guard(udpAudio.lock);
    auto &last = udpAudio.last;
    if (last && int32_t(number - *last) <= 0) return;
    auto push = [&](const uint8_t *p, unsigned n) {
        if (udpAudio.pending.size() == 8) udpAudio.pending.pop_front();
        auto &item = udpAudio.pending.emplace_back();
        memcpy(&item.packet, p, n);
        item.arrival = arrival;
    };
    // 副本只补紧邻的前一包，缺口更大时直接推进，不等待迟到的报文。
    if (size > current && (!last || number - *last > 1)) push(data + current, size - current);
    push(data, current);
    last = number;
    udpAudio.ready.notify_one();
}

struct OpusAudio {
    AVCodecContext *context{};
    AVPacket *packet{};
    AVFrame *frame{};
    int64_t previousPts{}, previousSent{}, previousArrival{}, jitterUs{};

    ~OpusAudio() {
        av_packet_free(&packet);
        av_frame_free(&frame);
        avcodec_free_context(&context);
    }

    bool open() {
        const auto *codec = avcodec_find_decoder_by_name("libopus");
        if (!codec) return false;
        context = avcodec_alloc_context3(codec);
        packet = av_packet_alloc();
        frame = av_frame_alloc();
        if (!context || !packet || !frame) return false;
        context->sample_rate = 48000;
        context->ch_layout = AV_CHANNEL_LAYOUT_STEREO;
        context->request_sample_fmt = AV_SAMPLE_FMT_S16;
        return avcodec_open2(context, codec, nullptr) == 0;
    }

    bool read(SOCKET socket, int length, int64_t pts, int64_t sent) {
        if (length < 1 || length > 1275 || pts <= 0 || sent < pts || sent < previousSent ||
            av_new_packet(packet, length) < 0 || !receiveAll(socket, packet->data, length))
            return false;
        return decode(pts, sent, nowUs());
    }

    bool readUdp() {
        for (;;) {
            std::unique_lock guard(udpAudio.lock);
            while (!closing && udpAudio.pending.empty())
                udpAudio.ready.wait_for(guard, std::chrono::milliseconds(100));
            if (closing) return false;
            auto item = udpAudio.pending.front();
            udpAudio.pending.pop_front();
            guard.unlock();
            auto &p = item.packet;
            int64_t pts = _byteswap_uint64(p.timestamp), sent = _byteswap_uint64(p.sent);
            if (pts <= 0 || sent < pts || sent < previousSent || nowUs() - item.arrival > 80000) continue;
            if (av_new_packet(packet, p.length()) < 0) return false;
            memcpy(packet->data, p.data + 2, p.length());
            if (decode(pts, sent, item.arrival)) return true;
            avcodec_flush_buffers(context);
            previousPts = 0;
        }
    }

    bool decode(int64_t pts, int64_t sent, int64_t arrival) {
        if (!previousPts || pts <= previousPts || pts - previousPts > 15000) {
            if (previousPts) avcodec_flush_buffers(context);
            jitterUs = 0;
        } else {
            // 只为当前播放余量未覆盖的抖动补缓冲，随后每秒收回 10 ms。
            auto variation = (arrival - previousArrival) - (sent - previousSent);
            auto needed = variation + (sent - pts) - audioDelayUs;
            jitterUs = std::clamp<int64_t>(std::max(jitterUs - 100, needed), 0, 20000);
        }
        previousPts = pts;
        previousSent = sent;
        previousArrival = arrival;
        int result = avcodec_send_packet(context, packet);
        av_packet_unref(packet);
        return result >= 0 && avcodec_receive_frame(context, frame) == 0 &&
            frame->format == AV_SAMPLE_FMT_S16 && frame->sample_rate == 48000 &&
            frame->ch_layout.nb_channels == 2 && frame->nb_samples == 480;
    }
};

class Audio {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<IAudioClient> client;
    Ptr<IAudioRenderClient> render;
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 capacity{};
    bool initialized{}, running{};
    const bool wan;
    const UINT32 frames;

public:
    explicit Audio(bool wan) : wan(wan), frames(wan ? 480 : 240) {}

    ~Audio() {
        if (running) client->Stop();
        render.Reset();
        client.Reset();
        if (ready) CloseHandle(ready);
        if (initialized) CoUninitialize();
    }

    bool open() {
        initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        if (!initialized) return false;
        Ptr<IMMDeviceEnumerator> enumerator;
        Ptr<IMMDevice> device;
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        return ready &&
            SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                       IID_PPV_ARGS(&enumerator))) &&
            SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
            SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                       reinterpret_cast<void **>(client.GetAddressOf()))) &&
            SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0, &format, nullptr)) &&
            SUCCEEDED(client->SetEventHandle(ready)) &&
            SUCCEEDED(client->GetBufferSize(&capacity)) && capacity >= frames &&
            SUCCEEDED(client->GetService(IID_PPV_ARGS(&render)));
    }

    bool write(const BYTE *pcm, int64_t pts, const std::atomic<int64_t>& offsetUs, int64_t jitterUs) {
        UINT32 queued;
        if (FAILED(client->GetCurrentPadding(&queued))) return false;
        const auto deadline = wan ? GetTickCount64() + 250 : 0;
        while (capacity - queued < frames) {
            DWORD result = WaitForSingleObject(ready, wan ? 25 : 250);
            if (wan && (closing || GetTickCount64() >= deadline)) return false;
            if (wan && result == WAIT_TIMEOUT) continue;
            if (result != WAIT_OBJECT_0 || FAILED(client->GetCurrentPadding(&queued))) return false;
        }
        const auto now = nowUs();
        const int64_t next = now + queued * 1000LL / 48;
        const int64_t target = pts + offsetUs.load() + audioDelayUs + jitterUs;
        const int64_t error = target - next;
        // 共享模式按设备周期消耗队列。广域网多容许一个 Opus 包的抖动。
        const int64_t limit = wan ? 25000 : 15000;
        if (error < -limit) return true;
        UINT32 silence = 0;
        if (error > (queued ? limit : 0))
            silence = std::min<int64_t>(error * 48 / 1000, capacity - queued - frames);
        BYTE *data;
        if (FAILED(render->GetBuffer(frames + silence, &data))) return false;
        memset(data, 0, silence * 4);
        memcpy(data + silence * 4, pcm, frames * 4);
        if (FAILED(render->ReleaseBuffer(frames + silence, 0))) return false;
        if (!running) {
            if (FAILED(client->Start())) return false;
            running = true;
        }
        return true;
    }
};

static void playAudio(SOCKET socket, const std::atomic<int64_t>& offsetUs, bool wan) {
    OpusAudio opus;
    std::optional<Audio> output;
    if (wan && !opus.open()) {
        fprintf(stderr, "无法初始化 Opus 解码器\n");
        return;
    }
    if (!wan && !output.emplace(false).open()) {
        fprintf(stderr, "WASAPI 播放失败\n");
        output.reset();
    }
    AudioPacket packet;
    int64_t retryAt = 0;
    for (;;) {
        int64_t pts;
        const BYTE *pcm = packet.data;
        if (datagram != INVALID_SOCKET) {
            if (!opus.readUdp()) return;
            pts = opus.previousPts;
        } else {
            if (!receiveAll(socket, &packet, 18)) return;
            pts = _byteswap_uint64(packet.timestamp);
            if (!pts && !packet.length()) {
                if (!receiveCursor(socket, _byteswap_uint64(packet.sent))) return;
                continue;
            }
            if (!wan && !receiveAll(socket, packet.data + 2, sizeof packet.data - 2)) return;
            if (wan && !opus.read(socket, packet.length(), pts, _byteswap_uint64(packet.sent))) return;
        }
        if (wan) {
            if (closing) return;
            // 远程会话切换可能暂时撤销音频端点。持续解码，只在有新包时重试输出。
            if (retryAt && nowUs() < retryAt) continue;
            if (!output) {
                if (!output.emplace(true).open()) output.reset();
                if (closing) return;
                // 设备初始化时间不计入下一包的网络抖动。
                opus.previousArrival = nowUs();
                opus.jitterUs = 0;
            }
            pcm = opus.frame->data[0];
        }
        if (!wan && !output) continue;
        if (output && output->write(pcm, pts, offsetUs, opus.jitterUs)) {
            retryAt = 0;
            continue;
        }
        if (!wan) {
            fprintf(stderr, "WASAPI 播放失败\n");
            output.reset();
            continue;
        }
        if (closing) return;
        if (!retryAt) fprintf(stderr, "音频设备不可用，等待恢复\n");
        output.reset();
        retryAt = nowUs() + 1000000;
    }
}
