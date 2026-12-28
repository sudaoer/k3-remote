#pragma once
#include <dcomp.h>

static constexpr UINT cursorChanged = WM_APP + 3;

struct CursorImage {
    int w, h, x, y;
    std::vector<uint32_t> pixels;

    D2D_MATRIX_3X2_F localTransform(POINT pos, RECT r) const {
        int cw = std::clamp(MulDiv(w, r.right-r.left, width), 1, 512);
        int ch = std::clamp(MulDiv(h, r.bottom-r.top, height), 1, 512);
        D2D_MATRIX_3X2_F matrix{};
        matrix._11 = float(cw)/w;
        matrix._22 = float(ch)/h;
        matrix._31 = std::clamp(pos.x, r.left, r.right-1) - std::min(cw-1, MulDiv(x, cw, w));
        matrix._32 = std::clamp(pos.y, r.top, r.bottom-1) - std::min(ch-1, MulDiv(y, ch, h));
        return matrix;
    }

    D2D_MATRIX_3X2_F remoteTransform(POINT pos, RECT r) const {
        D2D_MATRIX_3X2_F matrix{};
        matrix._11 = float(r.right-r.left)/width;
        matrix._22 = float(r.bottom-r.top)/height;
        matrix._31 = r.left + (pos.x-x)*matrix._11;
        matrix._32 = r.top + (pos.y-y)*matrix._22;
        return matrix;
    }
};

// ClipCursor 只限制热点，光标图像由视频窗口的合成图层裁剪。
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

    bool show(HWND window, const std::shared_ptr<const CursorImage> &next, RECT r, D2D_MATRIX_3X2_F matrix) {
        if (!device && !open(window)) return false;
        if (next != image && !upload(*next)) return false;
        image = next;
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

    void moveLocal(HWND window, POINT pos, RECT r) {
        const auto &s = shown.image;
        if (s && !layer.show(window, s, r, s->localTransform(pos, r))) layer = {};
    }

    void update(HWND window) {
        if (host != window) return;
        RECT client{};
        const auto &s = shown.image;
        if (!s || shown.locked || !GetClientRect(window, &client) || IsRectEmpty(&client) || IsIconic(window)) {
            layer.hide();
            return;
        }
        RECT r = frameRect(client, width, height);
        if (captured == window) {
            POINT p;
            if (GetCursorPos(&p) && ScreenToClient(window, &p)) moveLocal(window, p, r);
            else layer.hide();
        } else if (!shown.pos) layer.hide();
        else if (!layer.show(window, s, r, s->remoteTransform(*shown.pos, r))) layer = {};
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
