#pragma once

#include <dwmapi.h>
#include <uxtheme.h>
#include <string>

class Launcher {
    static constexpr UINT changed = WM_APP + 10, progress = WM_APP + 11, finished = WM_APP + 12;
    static constexpr DWORD style = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    static constexpr const wchar_t *codecs[] = {L"h264", L"h265", L"vp8", L"vp9", L"mjpeg"};
    HWND window{}, board{}, address{}, size{}, rate{}, codec{}, hint{}, full{}, status{}, action{}, details{}, logView{};
    HWND wan{}, targetLabel{}, target{}, maxLabel{}, maximum{}, units{}, udp{}, udpHint{};
    HFONT font{}, heading{};
    HBRUSH background{}, field{};
    COLORREF ink{}, subtle{}, accent{}, warning{};
    int dpi{};
    bool expanded{}, failed{}, closing{}, done{}, connected{};
    Settings settings;
    std::thread worker;
    std::atomic_bool cancel{};
    std::mutex lock;
    std::wstring stage, error, log;

    int px(int n) const { return MulDiv(n, dpi, 96); }

    void resize() {
        int extra = Button_GetCheck(wan) == BST_CHECKED ? 86 : 0;
        for (auto control : {targetLabel, target, maxLabel, maximum, units, udp, udpHint})
            ShowWindow(control, extra ? SW_SHOW : SW_HIDE);
        auto move = [&](HWND control, int x, int y) {
            SetWindowPos(control, nullptr, px(x), px(y + extra), 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        };
        move(status, 24, 341);
        move(action, 312, 343);
        RECT r{0, 0, px(448), px((expanded ? 532 : 406) + extra)};
        AdjustWindowRectEx(&r, style, FALSE, 0);
        RECT work{}, pos{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        int w = r.right - r.left, h = r.bottom - r.top;
        int x = (work.left + work.right - w) / 2, y = (work.top + work.bottom - h) / 2;
        if (IsWindowVisible(window)) {
            GetWindowRect(window, &pos);
            x = pos.left;
            y = pos.top;
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info))
                work = info.rcWork;
            y = std::max(work.top, std::min(pos.top, work.bottom - h));
        }
        if (expanded) {
            int trim = std::clamp(h - int(work.bottom - work.top), 0, px(extra));
            h -= trim;
            SetWindowPos(logView, nullptr, px(24), px(406 + extra), px(400),
                         std::max(px(30), px(106) - trim), SWP_NOZORDER | SWP_NOACTIVATE);
        }
        SetWindowPos(window, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void theme() {
        DWORD light = 1, bytes = sizeof(light);
        RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
        BOOL dark = !light;
        DwmSetWindowAttribute(window, 20, &dark, sizeof(dark));
        DeleteObject(background);
        DeleteObject(field);
        background = CreateSolidBrush(dark ? RGB(32,32,32) : RGB(246,247,249));
        field = CreateSolidBrush(dark ? RGB(48,48,48) : RGB(255,255,255));
        ink = dark ? RGB(246,246,246) : RGB(24,28,34);
        subtle = dark ? RGB(192,196,202) : RGB(87,95,106);
        accent = dark ? RGB(103,197,255) : RGB(0,99,177);
        warning = dark ? RGB(255,155,145) : RGB(174,38,28);
        for (auto control : {board, size, rate, codec, target, maximum, logView, details})
            SetWindowTheme(control, dark ? L"DarkMode_CFD" : L"Explorer", nullptr);
        SetWindowTheme(full, L"", L"");
        SetWindowTheme(wan, L"", L"");
        SetWindowTheme(udp, L"", L"");
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }

    void init() {
        auto dc = GetDC(window);
        dpi = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(window, dc);
        auto makeFont = [&](int height, int weight) {
            return CreateFontW(-px(height), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        };
        font = makeFont(15, FW_NORMAL);
        heading = makeFont(20, FW_SEMIBOLD);
        auto add = [&](const wchar_t *type, const wchar_t *text, DWORD flags,
                       int x, int y, int w, int h, int id = 0) {
            HWND control = CreateWindowW(type, text, WS_CHILD | WS_VISIBLE | flags,
                px(x), px(y), px(w), px(h), window, HMENU(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(control, WM_SETFONT, WPARAM(font), FALSE);
            return control;
        };
        auto combo = [&](int x, int y, int w, bool editable = true) {
            HWND control = add(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_AUTOHSCROLL |
                (editable ? CBS_DROPDOWN : CBS_DROPDOWNLIST), x, y, w, 260);
            SendMessageW(control, CB_SETITEMHEIGHT, -1, px(26));
            SendMessageW(control, CB_SETITEMHEIGHT, 0, px(24));
            SendMessageW(control, CB_LIMITTEXT, 255, 0);
            return control;
        };
        auto title = add(L"STATIC", L"连接设备", 0, 24, 17, 120, 31);
        SendMessageW(title, WM_SETFONT, WPARAM(heading), FALSE);
        address = add(L"STATIC", L"", SS_RIGHT, 146, 23, 278, 23);
        board = combo(24, 56, 400);
        for (auto &name : boardNames()) ComboBox_AddString(board, name.c_str());
        add(L"STATIC", L"分辨率", 0, 24, 109, 200, 23);
        add(L"STATIC", L"帧率 (FPS)", 0, 289, 109, 135, 23);
        size = combo(24, 136, 249);
        rate = combo(289, 136, 135);
        for (auto item : {L"1280x720", L"1366x768", L"1920x1080", L"2560x1440", L"3840x2160"})
            ComboBox_AddString(size, item);
        for (auto item : {L"24", L"30", L"60", L"90", L"120", L"144", L"165", L"240"})
            ComboBox_AddString(rate, item);
        add(L"STATIC", L"视频编码", 0, 24, 187, 200, 23);
        codec = combo(24, 214, 400, false);
        for (auto item : {L"H.264", L"H.265", L"VP8", L"VP9", L"MJPEG"}) ComboBox_AddString(codec, item);
        hint = add(L"STATIC", L"", 0, 24, 252, 400, 48);
        full = add(L"BUTTON", L"全屏启动", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 299, 110, 26);
        wan = add(L"BUTTON", L"广域网自适应", BS_AUTOCHECKBOX | WS_TABSTOP, 145, 299, 150, 26);
        constexpr DWORD number = WS_TABSTOP | WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL;
        targetLabel = add(L"STATIC", L"目标", 0, 24, 342, 40, 23);
        target = add(L"EDIT", L"0", number, 64, 340, 86, 27);
        maxLabel = add(L"STATIC", L"上限", 0, 168, 342, 40, 23);
        maximum = add(L"EDIT", L"0", number, 208, 340, 86, 27);
        units = add(L"STATIC", L"kbps · 0 自动", SS_RIGHT, 302, 342, 122, 23);
        for (auto control : {target, maximum})
            SendMessageW(control, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(5), px(5)));
        udp = add(L"BUTTON", L"UDP 音视频纠错", BS_AUTOCHECKBOX | WS_TABSTOP, 24, 381, 134, 26);
        udpHint = add(L"STATIC", L"需放行 UDP 5733，额外占用带宽", SS_RIGHT, 159, 383, 265, 23);
        details = add(L"BUTTON", L"查看日志", WS_TABSTOP, 312, 297, 112, 30);
        status = add(L"STATIC", L"就绪", SS_NOPREFIX, 24, 341, 275, 62);
        action = add(L"BUTTON", L"连接", WS_TABSTOP | BS_OWNERDRAW, 312, 343, 112, 40, IDOK);
        logView = add(L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | WS_TABSTOP, 24, 406, 400, 106);
        ShowWindow(details, SW_HIDE);
        ShowWindow(logView, SW_HIDE);
        theme();
        resize();
        auto saved = loadSettings();
        SetWindowTextW(board, saved.board.c_str());
        selectBoard(saved);
        SetFocus(action);
    }

    static std::wstring text(HWND control) {
        wchar_t value[256]{};
        GetWindowTextW(control, value, 256);
        return value;
    }

    void selectBoard(const Settings &s) {
        SetWindowTextW(size, (std::to_wstring(s.width) + L"x" + std::to_wstring(s.height)).c_str());
        SetWindowTextW(rate, std::to_wstring(s.fps).c_str());
        for (int i = 0; i < 5; ++i)
            if (s.codec == codecs[i]) ComboBox_SetCurSel(codec, i);
        Button_SetCheck(full, s.fullscreen ? BST_CHECKED : BST_UNCHECKED);
        Button_SetCheck(wan, s.wan ? BST_CHECKED : BST_UNCHECKED);
        Button_SetCheck(udp, s.udp ? BST_CHECKED : BST_UNCHECKED);
        SetWindowTextW(target, std::to_wstring(s.targetKbps).c_str());
        SetWindowTextW(maximum, std::to_wstring(s.maxKbps).c_str());
        SetWindowTextW(address, L"");
        SetTimer(window, 1, 350, nullptr);
        update();
    }

    bool update() {
        auto resolution = text(size), fps = text(rate);
        int w{}, h{}, f{};
        wchar_t separator{}, tail;
        if (swscanf(resolution.c_str(), L" %4d %lc %4d %lc", &w, &separator, &h, &tail) != 3 ||
            !wcschr(L"xX×", separator)) w = h = 0;
        if (swscanf(fps.c_str(), L" %3d %lc", &f, &tail) != 1) f = 0;
        bool adaptive = Button_GetCheck(wan) == BST_CHECKED;
        if (settings.wan != adaptive) resize();
        settings = {text(board), w, h, f, codecs[std::max(0, int(ComboBox_GetCurSel(codec)))],
                    Button_GetCheck(full) == BST_CHECKED, adaptive};
        if (adaptive) {
            auto kbps = [](HWND control) {
                auto value = text(control);
                if (value.empty() || value.size() > 6 || value.find_first_not_of(L"0123456789") != std::wstring::npos)
                    return -1;
                return std::stoi(value);
            };
            settings.targetKbps = kbps(target);
            settings.maxKbps = kbps(maximum);
            settings.udp = Button_GetCheck(udp) == BST_CHECKED;
        }
        auto problem = validateSettings(settings);
        SetWindowTextW(hint, problem.empty() ? bitrateHint(settings).c_str() : problem.c_str());
        EnableWindow(action, problem.empty());
        return problem.empty();
    }

    void toggleLog(bool show) {
        expanded = show;
        SetWindowTextW(details, show ? L"收起日志" : L"查看日志");
        ShowWindow(logView, show ? SW_SHOW : SW_HIDE);
        resize();
    }

    void stop() {
        cancel = true;
        EnableWindow(action, FALSE);
        SetWindowTextW(status, L"正在取消…");
    }

    void busy(bool active) {
        for (auto control : {board, size, rate, codec, full, wan, target, maximum, udp})
            EnableWindow(control, !active);
        SetWindowTextW(action, active ? L"取消" : L"连接");
        EnableWindow(action, TRUE);
        SetFocus(action);
    }

    void start() {
        if (!update()) return;
        KillTimer(window, 1);
        if (expanded) toggleLog(false);
        ShowWindow(details, SW_HIDE);
        failed = false;
        cancel = false;
        error.clear();
        log.clear();
        SetWindowTextW(status, L"正在连接…");
        busy(true);
        worker = std::thread([this] {
            connected = prepareSession(settings, cancel, error, log, [this](std::wstring message) {
                std::lock_guard guard(lock);
                stage = std::move(message);
                PostMessageW(window, progress, 0, 0);
            });
            PostMessageW(window, finished, 0, 0);
        });
    }

    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
        case WM_SETTINGCHANGE:
            if (action) theme();
            break;
        case WM_ERASEBKGND: {
            RECT r;
            GetClientRect(window, &r);
            FillRect(HDC(wp), &r, background);
            return 1;
        }
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            HWND control = HWND(lp);
            bool input = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX ||
                         control == logView || control == codec;
            SetTextColor(HDC(wp), control == status && failed ? warning :
                control == hint || control == address || control == udpHint ? subtle : ink);
            LOGBRUSH brush{};
            GetObjectW(input ? field : background, sizeof(brush), &brush);
            SetBkColor(HDC(wp), brush.lbColor);
            return LRESULT(input ? field : background);
        }
        case WM_DRAWITEM: {
            auto &item = *reinterpret_cast<DRAWITEMSTRUCT *>(lp);
            HDC dc = item.hDC;
            auto r = item.rcItem;
            FillRect(dc, &r, background);
            SelectObject(dc, GetStockObject(NULL_PEN));
            SelectObject(dc, GetStockObject(DC_BRUSH));
            SetDCBrushColor(dc, item.itemState & (ODS_DISABLED | ODS_SELECTED) ? subtle : accent);
            RoundRect(dc, 0, 0, r.right, r.bottom, px(10), px(10));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, GetGValue(accent) > 150 ? RGB(0,0,0) : RGB(255,255,255));
            DrawTextW(dc, text(action).c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            if (item.itemState & ODS_FOCUS) {
                InflateRect(&r, -px(3), -px(3));
                DrawFocusRect(dc, &r);
            }
            return TRUE;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == IDCANCEL) {
                if (worker.joinable()) stop();
                else done = true;
            } else if (LOWORD(wp) == IDOK) {
                if (worker.joinable()) stop();
                else start();
            } else if (HWND(lp) == details && HIWORD(wp) == BN_CLICKED) {
                toggleLog(!expanded);
            } else if (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == CBN_EDITCHANGE ||
                       ((HWND(lp) == wan || HWND(lp) == udp) && HIWORD(wp) == BN_CLICKED) ||
                       ((HWND(lp) == target || HWND(lp) == maximum) && HIWORD(wp) == EN_CHANGE)) {
                PostMessageW(window, changed, HWND(lp) == board, 0);
            }
            return 0;
        case changed:
            if (worker.joinable()) return 0;
            if (wp) selectBoard(loadSettings(text(board)));
            else update();
            return 0;
        case WM_TIMER:
            KillTimer(window, 1);
            if (!worker.joinable() && validBoardName(text(board)))
                SetWindowTextW(address, previewAddress(text(board)).c_str());
            return 0;
        case progress: {
            std::lock_guard guard(lock);
            if (!cancel) SetWindowTextW(status, stage.c_str());
            return 0;
        }
        case finished:
            worker.join();
            if (connected && cancel) {
                connected = false;
                worker = std::thread([this] {
                    closeStreams();
                    if (!stopService(settings.board, log)) error = L"无法确认板端服务已停止。";
                    PostMessageW(window, finished, 0, 0);
                });
                return 0;
            }
            if (connected || closing) done = true;
            else {
                failed = !cancel || !error.empty();
                SetWindowTextW(status, error.empty() ? L"已取消" : error.c_str());
                busy(false);
                if (!log.empty()) {
                    SetWindowTextW(logView, log.c_str());
                    ShowWindow(details, SW_SHOW);
                }
            }
            return 0;
        case WM_CLOSE:
            closing = true;
            if (worker.joinable()) stop();
            else done = true;
            return 0;
        }
        return DefWindowProcW(window, msg, wp, lp);
    }

public:
    bool show(Settings &out) {
        WNDCLASSW wc{};
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"K3Launcher";
        wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            auto self = reinterpret_cast<Launcher *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (self) return self->handle(msg, wp, lp);
            return DefWindowProcW(hwnd, msg, wp, lp);
        };
        if (!RegisterClassW(&wc)) return false;
        window = CreateWindowW(wc.lpszClassName, L"K3 远程显示器", style, 0, 0, 0, 0,
                               nullptr, nullptr, wc.hInstance, nullptr);
        if (!window) return false;
        SetWindowLongPtrW(window, GWLP_USERDATA, LONG_PTR(this));
        init();
        ShowWindow(window, SW_SHOW);
        MSG msg;
        while (!done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (IsDialogMessageW(window, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (worker.joinable()) {
            cancel = true;
            worker.join();
            if (connected) {
                closeStreams();
                stopService(settings.board, log);
                connected = false;
            }
        }
        DestroyWindow(window);
        DeleteObject(font);
        DeleteObject(heading);
        DeleteObject(field);
        DeleteObject(background);
        if (connected) out = settings;
        return connected;
    }
};

static bool showLauncher(Settings &out) {
    return Launcher{}.show(out);
}
