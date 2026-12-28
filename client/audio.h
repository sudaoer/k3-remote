#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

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
        auto arrival = nowUs();
        if (!previousPts || pts <= previousPts || pts - previousPts > 15000) {
            if (previousPts) avcodec_flush_buffers(context);
            jitterUs = 0;
        } else {
            // 只为当前播放余量未覆盖的抖动补缓冲，随后每秒收回 10 ms。
            auto variation = (arrival - previousArrival) - (sent - previousSent);
            auto needed = variation + (sent - pts) - audioDelayUs;
            jitterUs = std::clamp<int64_t>(std::max(jitterUs - 100, needed), 0, 30000);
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
        // 共享模式按设备周期消耗队列，避免将周期内的波动误判为时钟漂移。
        if (error < -15000) return true;
        UINT32 silence = 0;
        if (error > (queued ? 15000 : 0))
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
        return;
    }
    struct Packet {
        uint64_t timestamp;
        uint64_t sent;
        BYTE data[240 * 4];
    } packet;
    static_assert(sizeof packet == 976);
    int64_t retryAt = 0;
    while (receiveAll(socket, &packet, wan ? 18 : sizeof packet)) {
        const int64_t pts = _byteswap_uint64(packet.timestamp);
        const BYTE *pcm = packet.data;
        if (wan) {
            int length = (packet.data[0] << 8) | packet.data[1];
            if (!pts && !length) {
                if (!receiveCursor(socket, _byteswap_uint64(packet.sent))) return;
                continue;
            }
            if (!opus.read(socket, length, pts, _byteswap_uint64(packet.sent)) || closing) return;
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
        if (output && output->write(pcm, pts, offsetUs, opus.jitterUs)) {
            retryAt = 0;
            continue;
        }
        if (!wan) {
            fprintf(stderr, "WASAPI 播放失败\n");
            return;
        }
        if (closing) return;
        if (!retryAt) fprintf(stderr, "音频设备不可用，等待恢复\n");
        output.reset();
        retryAt = nowUs() + 1000000;
    }
}
