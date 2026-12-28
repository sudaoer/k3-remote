#pragma once
#include <dcomp.h>

static constexpr UINT cursorChanged = WM_APP + 3;

struct CursorImage {
    int w, h, x, y;
    std::vector<uint32_t> pixels;

    HCURSOR create(int cw, int ch) const {
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), cw, -ch, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        void *data{};
        ICONINFO icon{};
        icon.xHotspot = std::min(cw-1, MulDiv(x, cw, w));
        icon.yHotspot = std::min(ch-1, MulDiv(y, ch, h));
        icon.hbmColor = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        if (!icon.hbmColor) return nullptr;
        // Wayland 和 DirectComposition 使用预乘 Alpha，系统光标接收直通颜色。
        for (int j = 0; j < ch; ++j) for (int i = 0; i < cw; ++i) {
            auto p = pixels[((2*j+1)*h/(2*ch))*w + (2*i+1)*w/(2*cw)];
            auto a = p >> 24;
            if (a && a != 255) {
                auto channel = [=](int n) {
                    return std::min(255u, (((p >> n) & 255u)*255 + a/2)/a) << n;
                };
                p = (a << 24) | channel(16) | channel(8) | channel(0);
            }
            static_cast<uint32_t *>(data)[j*cw+i] = a ? p : 0;
        }
        std::vector<WORD> mask(((cw+15)/16)*ch, 0xffff);
        icon.hbmMask = CreateBitmap(cw, ch, 1, 1, mask.data());
        HCURSOR handle = icon.hbmMask ? CreateIconIndirect(&icon) : nullptr;
        if (icon.hbmMask) DeleteObject(icon.hbmMask);
        DeleteObject(icon.hbmColor);
        return handle;
    }
};

// 释放键鼠后，光标和视频共享同一个 HWND，裁剪范围为窗口内的视频矩形。
struct CursorLayer {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11DeviceContext> context;
    Ptr<IDCompositionDevice> device;
    Ptr<IDCompositionTarget> target;
    Ptr<IDCompositionVisual> root, pointer;
    std::shared_ptr<const CursorImage> image;

    bool open(HWND window) {
        static const auto d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        static const auto dcomp = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!d3d || !dcomp) return false;
        auto create = reinterpret_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(d3d, "D3D11CreateDevice"));
        auto compose = reinterpret_cast<decltype(&DCompositionCreateDevice)>(GetProcAddress(dcomp, "DCompositionCreateDevice"));
        Ptr<ID3D11Device> gpu;
        Ptr<IDXGIDevice> dxgi;
        return create && compose &&
            SUCCEEDED(create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                             nullptr, 0, D3D11_SDK_VERSION, &gpu, nullptr, &context)) &&
            SUCCEEDED(gpu.As(&dxgi)) && SUCCEEDED(compose(dxgi.Get(), IID_PPV_ARGS(&device))) &&
            SUCCEEDED(device->CreateTargetForHwnd(window, FALSE, &target)) &&
            SUCCEEDED(device->CreateVisual(&root)) && SUCCEEDED(device->CreateVisual(&pointer)) &&
            SUCCEEDED(root->AddVisual(pointer.Get(), FALSE, nullptr)) && SUCCEEDED(target->SetRoot(root.Get()));
    }

    bool upload(const CursorImage &s) {
        Ptr<IDCompositionSurface> surface;
        Ptr<IDXGISurface> buffer;
        Ptr<ID3D11Texture2D> texture;
        POINT p{};
        if (FAILED(device->CreateSurface(s.w, s.h, DXGI_FORMAT_B8G8R8A8_UNORM,
                                         DXGI_ALPHA_MODE_PREMULTIPLIED, &surface)) ||
            FAILED(surface->BeginDraw(nullptr, IID_PPV_ARGS(&buffer), &p))) return false;
        if (SUCCEEDED(buffer.As(&texture))) {
            D3D11_BOX box{UINT(p.x), UINT(p.y), 0, UINT(p.x+s.w), UINT(p.y+s.h), 1};
            context->UpdateSubresource(texture.Get(), 0, &box, s.pixels.data(), s.w*4, 0);
        }
        return SUCCEEDED(surface->EndDraw()) && texture && SUCCEEDED(pointer->SetContent(surface.Get()));
    }

    bool show(HWND window, std::shared_ptr<const CursorImage> next, POINT pos, RECT r) {
        if (!device && !open(window)) return false;
        if (next != image && !upload(*next)) return false;
        image = next;
        float sx = float(r.right-r.left)/width, sy = float(r.bottom-r.top)/height;
        D2D_MATRIX_3X2_F matrix{};
        matrix._11 = sx;
        matrix._22 = sy;
        matrix._31 = r.left + (pos.x-next->x)*sx;
        matrix._32 = r.top + (pos.y-next->y)*sy;
        return SUCCEEDED(root->SetClip(D2D_RECT_F{float(r.left), float(r.top), float(r.right), float(r.bottom)})) &&
            SUCCEEDED(pointer->SetTransform(matrix)) && SUCCEEDED(device->Commit());
    }

    void hide() {
        if (!image) return;
        pointer->SetContent(nullptr);
        device->Commit();
        image.reset();
    }
};

struct RemoteCursor {
    struct State {
        std::shared_ptr<const CursorImage> image;
        std::optional<POINT> pos;
        bool locked{};
    } latest, shown;
    std::mutex lock;
    HWND host{};
    bool posted{}, stopped{};
    HCURSOR local{};
    CursorLayer layer;

    void notify() {
        if (host && !posted) posted = PostMessageW(host, cursorChanged, 0, 0) != FALSE;
    }

    void unlock() {
        std::lock_guard guard(lock);
        if (!latest.locked) return;
        latest.locked = false;
        notify();
    }

    void update(HWND window) {
        if (host != window) return;
        RECT client{};
        GetClientRect(window, &client);
        RECT r = frameRect(client, width, height);
        const auto &s = shown.image;
        if (!s || shown.locked || captured == window || !shown.pos || IsRectEmpty(&client) || IsIconic(window))
            layer.hide();
        else if (!layer.show(window, s, *shown.pos, r))
            layer = {};
        HCURSOR previous = local;
        local = nullptr;
        if (captured == window) {
            if (s && !shown.locked)
                local = s->create(std::clamp(MulDiv(s->w, r.right-r.left, width), 1, 512),
                                  std::clamp(MulDiv(s->h, r.bottom-r.top, height), 1, 512));
            SetCursor(local);
        }
        if (previous) DestroyCursor(previous);
    }

    void refresh(HWND window, bool attach = false) {
        State state;
        {
            std::lock_guard guard(lock);
            if (attach) {
                host = window;
                stopped = false;
            }
            if (host != window) return;
            posted = false;
            state = latest;
        }
        bool changed = state.image != shown.image;
        bool modeChanged = state.locked != shown.locked;
        shown = std::move(state);
        if (modeChanged && captured == window && !confineMouse(window)) releaseInput(window);
        else if (changed || modeChanged || captured != window) update(window);
    }

    void close() {
        {
            std::lock_guard guard(lock);
            host = nullptr;
            posted = false;
            stopped = true;
            latest = {};
        }
        shown = {};
        layer = {};
        if (local && GetCursor() == local) SetCursor(nullptr);
        if (local) DestroyCursor(local);
        local = nullptr;
    }
};
static RemoteCursor remoteCursor;

static bool receiveCursor(SOCKET socket, uint64_t bytes) {
    Byte type;
    if ((bytes != 1 && (bytes < 9 || bytes > 9 + 256*256*4)) || !receiveAll(socket, &type, 1))
        return false;
    std::shared_ptr<CursorImage> shape;
    POINT pos{};
    if (type == 0 || type == 3 || type == 4) {
        if (bytes != 1) return false;
    } else if (type == 1) {
        uint16_t a[4];
        if (bytes < 13 || !receiveAll(socket, a, 8)) return false;
        int w = ntohs(a[0]), h = ntohs(a[1]), x = ntohs(a[2]), y = ntohs(a[3]);
        if (!w || w > 256 || !h || h > 256 || x >= w || y >= h || bytes != 9u + w*h*4)
            return false;
        shape = std::make_shared<CursorImage>(w, h, x, y, std::vector<uint32_t>(w*h));
        if (!receiveAll(socket, shape->pixels.data(), w*h*4)) return false;
    } else if (type == 2) {
        uint32_t xy[2];
        if (bytes != 9 || !receiveAll(socket, xy, 8)) return false;
        pos = {LONG(ntohl(xy[0])), LONG(ntohl(xy[1]))};
        if (pos.x < -512 || pos.x > width+512 || pos.y < -512 || pos.y > height+512) return false;
    } else return false;
    auto &cursor = remoteCursor;
    std::lock_guard guard(cursor.lock);
    if (cursor.stopped) return true;
    if (type == 3 || type == 4) cursor.latest.locked = type == 3;
    else if (type == 2) cursor.latest.pos = pos;
    else if (type == 1) cursor.latest.image = std::move(shape);
    else {
        cursor.latest.image.reset();
        cursor.latest.pos.reset();
    }
    cursor.notify();
    return true;
}
