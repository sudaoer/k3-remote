#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

class Audio {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<IAudioClient> client;
    Ptr<IAudioRenderClient> render;
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 capacity{};
    bool running{};
    static constexpr int frames = 240;

public:
    ~Audio() {
        if (running) client->Stop();
        render.Reset();
        client.Reset();
        if (ready) CloseHandle(ready);
    }

    bool open() {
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

    bool play(SOCKET socket, std::atomic<int64_t>& offsetUs) {
        struct Packet {
            uint64_t timestamp;
            uint64_t sent;
            BYTE pcm[frames * 4];
        } packet;
        static_assert(sizeof packet == 976);
        int64_t minimum = INT64_MAX, start = nowUs();
        while (receiveAll(socket, &packet, sizeof packet)) {
            const int64_t pts = _byteswap_uint64(packet.timestamp);
            // 每秒使用网络排队最少的包估算两端单调时钟之差。
            auto arrival = nowUs();
            minimum = std::min(minimum, arrival - int64_t(_byteswap_uint64(packet.sent)));
            if (arrival - start >= 1000000) {
                auto delta = minimum - offsetUs.load();
                offsetUs += std::clamp<int64_t>(delta, -1000, 1000);
                minimum = INT64_MAX;
                start = arrival;
            }
            UINT32 queued;
            if (FAILED(client->GetCurrentPadding(&queued))) return false;
            while (capacity - queued < frames) {
                if (WaitForSingleObject(ready, 250) != WAIT_OBJECT_0 ||
                    FAILED(client->GetCurrentPadding(&queued))) return false;
            }
            const auto now = nowUs();
            const int64_t next = now + queued * 1000LL / 48;
            const int64_t target = pts + offsetUs.load() + audioDelayUs;
            const int64_t error = target - next;
            // 共享模式按设备周期消耗队列，避免将周期内的波动误判为时钟漂移。
            if (error < -15000) continue;
            UINT32 silence = 0;
            if (error > (queued ? 15000 : 0))
                silence = std::min<int64_t>(error * 48 / 1000, capacity - queued - frames);
            BYTE *data;
            if (FAILED(render->GetBuffer(frames + silence, &data))) return false;
            memset(data, 0, silence * 4);
            memcpy(data + silence * 4, packet.pcm, sizeof packet.pcm);
            if (FAILED(render->ReleaseBuffer(frames + silence, 0))) return false;
            if (!running) {
                if (FAILED(client->Start())) return false;
                running = true;
            }
        }
        return true;
    }
};

static void playAudio(SOCKET socket, std::atomic<int64_t>& offsetUs) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        fprintf(stderr, "音频线程 COM 初始化失败\n");
        return;
    }
    {
        Audio audio;
        if (!audio.open() || !audio.play(socket, offsetUs))
            fprintf(stderr, "WASAPI 播放失败\n");
    }
    CoUninitialize();
}
