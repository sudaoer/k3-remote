#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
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
    bool running{};
    UINT32 frames = 240;
    OpusAudio opus;

public:
    ~Audio() {
        if (running) client->Stop();
        render.Reset();
        client.Reset();
        if (ready) CloseHandle(ready);
    }

    bool open(bool wan) {
        if (wan) {
            if (!opus.open()) return false;
            frames = 480;
        }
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

    bool play(SOCKET socket, const std::atomic<int64_t>& offsetUs) {
        struct Packet {
            uint64_t timestamp;
            uint64_t sent;
            BYTE data[240 * 4];
        } packet;
        static_assert(sizeof packet == 976);
        while (receiveAll(socket, &packet, opus.context ? 18 : sizeof packet)) {
            const int64_t pts = _byteswap_uint64(packet.timestamp);
            const BYTE *pcm = packet.data;
            if (opus.context) {
                int length = (packet.data[0] << 8) | packet.data[1];
                if (!opus.read(socket, length, pts, _byteswap_uint64(packet.sent))) return false;
                pcm = opus.frame->data[0];
            }
            UINT32 queued;
            if (FAILED(client->GetCurrentPadding(&queued))) return false;
            while (capacity - queued < frames) {
                if (WaitForSingleObject(ready, 250) != WAIT_OBJECT_0 ||
                    FAILED(client->GetCurrentPadding(&queued))) return false;
            }
            const auto now = nowUs();
            const int64_t next = now + queued * 1000LL / 48;
            const int64_t target = pts + offsetUs.load() + audioDelayUs + opus.jitterUs;
            const int64_t error = target - next;
            // 共享模式按设备周期消耗队列，避免将周期内的波动误判为时钟漂移。
            if (error < -15000) continue;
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
        }
        return true;
    }
};

static void playAudio(SOCKET socket, const std::atomic<int64_t>& offsetUs, bool wan) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        fprintf(stderr, "音频线程 COM 初始化失败\n");
        return;
    }
    {
        Audio audio;
        if (!audio.open(wan) || !audio.play(socket, offsetUs))
            fprintf(stderr, "WASAPI 播放失败\n");
    }
    CoUninitialize();
}
