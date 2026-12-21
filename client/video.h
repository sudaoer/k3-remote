#pragma once
#include <memory>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

class Video {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<IDXGIFactory4> factory;
    Ptr<IDXGISwapChain2> chain;
    Ptr<ID3D11VideoProcessorEnumerator> formats;
    Ptr<ID3D11VideoProcessor> processor;
    Ptr<ID3D11VideoProcessorOutputView> output;
    AVD3D11VADeviceContext *device{};
    AVBufferRef *reference{};
    HANDLE ready{};
    int srcW{}, srcH{}, dstW{}, dstH{};
    UINT frameRate{};
    static constexpr UINT flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    // 与 FFmpeg 解码线程共用同一个 D3D11 即时上下文。
    struct Lock {
        AVD3D11VADeviceContext *d;
        explicit Lock(AVD3D11VADeviceContext *d) : d(d) { d->lock(d->lock_ctx); }
        ~Lock() { d->unlock(d->lock_ctx); }
    };

    bool prepare(int w, int h, int width, int height) {
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
        desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        desc.InputFrameRate = desc.OutputFrameRate = {frameRate, 1};
        desc.InputWidth = w;
        desc.InputHeight = h;
        desc.OutputWidth = width;
        desc.OutputHeight = height;
        desc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        auto vd = device->video_device;
        UINT inputFlags{}, outputFlags{};
        if (FAILED(vd->CreateVideoProcessorEnumerator(&desc, formats.ReleaseAndGetAddressOf())) ||
            FAILED(formats->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &inputFlags)) ||
            !(inputFlags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
            FAILED(formats->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &outputFlags)) ||
            !(outputFlags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) ||
            FAILED(vd->CreateVideoProcessor(formats.Get(), 0, processor.ReleaseAndGetAddressOf())))
            return false;
        auto vc = device->video_context;
        vc->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
        RECT source{0, 0, w, h};
        vc->VideoProcessorSetStreamSourceRect(processor.Get(), 0, TRUE, &source);
        D3D11_VIDEO_COLOR black{};
        black.RGBA.A = 1;
        vc->VideoProcessorSetOutputBackgroundColor(processor.Get(), FALSE, &black);
        return true;
    }

    bool create(HWND window, int width, int height) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width;
        desc.Height = height;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        desc.Flags = flags;
        Ptr<IDXGISwapChain1> swap;
        if (FAILED(factory->CreateSwapChainForHwnd(device->device, window, &desc, nullptr, nullptr, &swap)) ||
            FAILED(swap.As(&chain))) return false;
        factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
        if (FAILED(chain->SetMaximumFrameLatency(1))) return false;
        ready = chain->GetFrameLatencyWaitableObject();
        return ready != nullptr;
    }

public:
    ~Video() {
        if (ready) CloseHandle(ready);
        av_buffer_unref(&reference);
    }

    void enable(AVCodecContext *codec, int width, int height, UINT fps) {
        AVBufferRef *ref{};
        if (av_hwdevice_ctx_create(&ref, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) < 0)
            return;
        auto hw = reinterpret_cast<AVHWDeviceContext *>(ref->data);
        auto d = static_cast<AVD3D11VADeviceContext *>(hw->hwctx);
        Ptr<IDXGIDevice> dxgi;
        Ptr<IDXGIAdapter> adapter;
        if (!d->video_device || !d->video_context ||
            FAILED(d->device->QueryInterface(IID_PPV_ARGS(&dxgi))) ||
            FAILED(dxgi->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
            av_buffer_unref(&ref);
            return;
        }
        device = d;
        reference = ref;
        frameRate = fps;
        if (!prepare(width, height, width, height)) return;
        codec->hw_device_ctx = av_buffer_ref(ref);
        if (!codec->hw_device_ctx) return;
        codec->get_format = [](AVCodecContext *context, const AVPixelFormat *p) {
            for (auto f = p; *f != AV_PIX_FMT_NONE; ++f)
                if (*f == AV_PIX_FMT_D3D11) return *f;
            return avcodec_default_get_format(context, p);
        };
    }

    static std::shared_ptr<AVFrame> retain(const AVFrame *frame) {
        return {av_frame_clone(frame), [](AVFrame *p) { av_frame_free(&p); }};
    }

    bool present(HWND window, const AVFrame *frame, RECT target, RECT client, bool &presented) {
        int width = client.right, height = client.bottom;
        bool changed = srcW != frame->width || srcH != frame->height ||
                       dstW != width || dstH != height;
        auto texture = reinterpret_cast<ID3D11Texture2D *>(frame->data[0]);
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc{};
        desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        desc.Texture2D.ArraySlice = UINT(reinterpret_cast<uintptr_t>(frame->data[1]));
        Ptr<ID3D11VideoProcessorInputView> input;
        {
            Lock lock(device);
            if (changed && !prepare(frame->width, frame->height, width, height)) return false;
            if (FAILED(device->video_device->CreateVideoProcessorInputView(
                    texture, formats.Get(), &desc, &input))) return false;
        }

        if (!chain) {
            if (!create(window, width, height)) return false;
        } else if (changed) {
            Lock lock(device);
            output.Reset();
            if (FAILED(chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, flags))) return false;
        }
        if (changed) {
            Ptr<ID3D11Texture2D> buffer;
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view{};
            view.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
                FAILED(device->video_device->CreateVideoProcessorOutputView(
                    buffer.Get(), formats.Get(), &view, &output))) return false;
            srcW = frame->width;
            srcH = frame->height;
            dstW = width;
            dstH = height;
        }

        // 队列占满时跳过本帧，下一次重绘直接取最新画面。
        DWORD wait = WaitForSingleObject(ready, 0);
        if (wait == WAIT_TIMEOUT) return true;
        if (wait != WAIT_OBJECT_0) return false;
        Lock lock(device);
        auto vc = device->video_context;
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE color{};
        color.YCbCr_Matrix = frame->colorspace == AVCOL_SPC_BT709;
        color.Nominal_Range = frame->color_range == AVCOL_RANGE_JPEG
            ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
            : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        vc->VideoProcessorSetStreamColorSpace(processor.Get(), 0, &color);
        vc->VideoProcessorSetStreamDestRect(processor.Get(), 0, TRUE, &target);
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = input.Get();
        if (FAILED(vc->VideoProcessorBlt(processor.Get(), output.Get(), 0, 1, &stream)))
            return false;
        HRESULT result = chain->Present(0, 0);
        presented = result == S_OK;
        return SUCCEEDED(result);
    }
};
