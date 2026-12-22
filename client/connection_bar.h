#pragma once

static HWND connectionBar;
static int barDpi, barLeft = -1;
static bool pinned = true;

static int barPx(int n) { return MulDiv(n, barDpi, 96); }

static void layoutBar(HWND window) {
    if (!connectionBar || !IsWindowVisible(window)) return;
    KillTimer(connectionBar, 1);
    if (!fullscreen || IsIconic(window)) {
        ShowWindow(connectionBar, SW_HIDE);
        return;
    }
    RECT r = windowMonitor(window).rcMonitor;
    int available = r.right - r.left;
    int w = std::min(available, barPx(520));
    if (barLeft < 0) barLeft = (available - w) / 2;
    barLeft = std::clamp(barLeft, 0, available - w);
    if (!pinned) SetTimer(connectionBar, 1, 1200, nullptr);
    SetWindowPos(connectionBar, nullptr, r.left + barLeft, r.top, w, barPx(34),
                 SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
    InvalidateRect(connectionBar, nullptr, FALSE);
}

// 捕获时鼠标消息交给主窗口，黑边还可能使指针无法到达屏幕顶端。
static bool revealBar(HWND window, POINT p) {
    RECT bar;
    GetWindowRect(connectionBar, &bar);
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&bar), 2);
    if (p.x < bar.left || p.x >= bar.right) return false;
    RECT client;
    GetClientRect(window, &client);
    int top = captured ? frameRect(client, width, height).top : 0;
    if (p.y != top && !(IsWindowVisible(connectionBar) && PtInRect(&bar, p))) return false;
    releaseInput(window);
    layoutBar(window);
    return true;
}

enum class BarPart { none, title, pin, minimize, restore, close };

static RECT partRect(BarPart part, RECT r) {
    int w = barPx(44);
    switch (part) {
    case BarPart::pin: r.right = w; break;
    case BarPart::title: r.left = w; r.right -= 3*w; break;
    case BarPart::minimize: r.left = r.right - 3*w; r.right -= 2*w; break;
    case BarPart::restore: r.left = r.right - 2*w; r.right -= w; break;
    case BarPart::close: r.left = r.right - w; break;
    default: break;
    }
    return r;
}

static BarPart barHit(RECT r, POINT p) {
    if (!PtInRect(&r, p)) return BarPart::none;
    for (auto part : {BarPart::pin, BarPart::minimize, BarPart::restore, BarPart::close}) {
        RECT hit = partRect(part, r);
        if (PtInRect(&hit, p)) return part;
    }
    return BarPart::title;
}

static void paintBar(HWND bar, RECT r, BarPart hover) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(bar, &ps);
    auto fill = [&](RECT area, COLORREF color) {
        SetDCBrushColor(dc, color);
        FillRect(dc, &area, (HBRUSH)GetStockObject(DC_BRUSH));
    };
    fill(r, RGB(0,91,159));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255,255,255));
    auto draw = [&](BarPart part, const wchar_t *text, const wchar_t *face, int size) {
        RECT area = partRect(part, r);
        if (part == hover && part != BarPart::title)
            fill(area, part == BarPart::close ? RGB(196,43,28) : RGB(36,126,191));
        HFONT font = CreateFontW(-barPx(size), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
        auto old = SelectObject(dc, font);
        DrawTextW(dc, text, -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old);
        DeleteObject(font);
    };
    constexpr auto icons = L"Segoe MDL2 Assets";
    wchar_t board[256]{};
    GetWindowTextW(bar, board, std::size(board));
    draw(BarPart::title, board, L"Segoe UI", 14);
    draw(BarPart::pin, pinned ? L"\uE77A" : L"\uE718", icons, 15);
    draw(BarPart::minimize, L"\uE921", icons, 11);
    draw(BarPart::restore, L"\uE923", icons, 11);
    draw(BarPart::close, L"\uE8BB", icons, 11);
    EndPaint(bar, &ps);
}

static LRESULT CALLBACK barProcedure(HWND bar, UINT msg, WPARAM wp, LPARAM lp) {
    static BarPart hover, pressed;
    static POINT anchor;
    HWND window = GetWindow(bar, GW_OWNER);
    RECT r;
    GetClientRect(bar, &r);
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_PAINT:
        paintBar(bar, r, hover);
        return 0;
    case WM_TIMER: {
        POINT cursor;
        GetCursorPos(&cursor);
        ScreenToClient(bar, &cursor);
        if (fullscreen && !pinned && GetCapture() != bar && !PtInRect(&r, cursor)) {
            KillTimer(bar, 1);
            ShowWindow(bar, SW_HIDE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        hover = BarPart::none;
        InvalidateRect(bar, nullptr, FALSE);
        if (fullscreen && !pinned) SetTimer(bar, 1, 800, nullptr);
        return 0;
    case WM_MOUSEMOVE:
        if (pressed == BarPart::title) {
            if (p.y - anchor.y >= barPx(24)) {
                ClientToScreen(bar, &p);
                ReleaseCapture();
                toggleFullscreen(window);
                GetWindowRect(window, &r);
                SetWindowPos(window, nullptr, p.x - (r.right-r.left)/2, p.y - barPx(16),
                             0, 0, SWP_NOSIZE | SWP_NOZORDER);
                if (GetAsyncKeyState(VK_LBUTTON) < 0)
                    PostMessageW(window, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(p.x, p.y));
            } else {
                barLeft = std::max<int>(0, barLeft + p.x - anchor.x);
                layoutBar(window);
            }
            return 0;
        }
        if (auto part = barHit(r, p); hover != part) {
            hover = part;
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, bar, 0};
            TrackMouseEvent(&track);
            InvalidateRect(bar, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        SetForegroundWindow(window);
        anchor = p;
        pressed = barHit(r, p);
        SetCapture(bar);
        return 0;
    case WM_CAPTURECHANGED:
        pressed = BarPart::none;
        return 0;
    case WM_LBUTTONUP: {
        auto action = pressed;
        ReleaseCapture();
        if (action != barHit(r, p)) return 0;
        switch (action) {
        case BarPart::pin:
            pinned = !pinned;
            layoutBar(window);
            break;
        case BarPart::minimize: ShowWindow(window, SW_MINIMIZE); break;
        case BarPart::restore: toggleFullscreen(window); break;
        case BarPart::close: PostMessageW(window, WM_CLOSE, 0, 0); break;
        default: break;
        }
        return 0;
    }
    }
    return DefWindowProcW(bar, msg, wp, lp);
}

static HWND createConnectionBar(HWND window) {
    HDC dc = GetDC(window);
    barDpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(window, dc);
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = barProcedure;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"K3ConnectionBar";
    if (!RegisterClassW(&wc)) return nullptr;
    return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, nullptr,
        WS_POPUP, 0, 0, 0, 0, window, nullptr, wc.hInstance, nullptr);
}
