#include <cassert>
#define wmain clientMain
#include "../client/main.cpp"
#undef wmain

static void move(LONG x, LONG y, USHORT flags = 0) {
    RAWMOUSE mouse{};
    mouse.usFlags = flags;
    mouse.lLastX = x;
    mouse.lLastY = y;
    relativeMotion(nullptr, mouse);
}

static void check(size_t index, int type, int x, int y) {
    const auto &p = pendingInput.at(index);
    assert(p[0] == type && int16_t(p[2]*256+p[3]) == x && int16_t(p[4]*256+p[5]) == y);
}

static void checkMouseMenu() {
    HWND window = CreateWindowW(L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 640, 480,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    assert(window);
    pendingInput = {{3}};
    inputOffset = 0;
    setupSystemMenu(window);
    assert(pendingInput.size() == 1);
    HMENU menu = GetSystemMenu(window, FALSE);
    auto selected = [&](UINT mode) {
        assert(relativeMouse == (mode == relativeMode));
        for (UINT id : {absoluteMode, relativeMode}) {
            UINT state = GetMenuState(menu, id, MF_BYCOMMAND);
            assert(state != UINT(-1) && bool(state & MF_CHECKED) == (id == mode));
        }
    };
    selected(wan ? absoluteMode : relativeMode);
    for (UINT mode : {relativeMode, absoluteMode, absoluteMode, relativeMode}) {
        bool previous = relativeMouse;
        size_t size = pendingInput.size();
        procedure(window, WM_SYSCOMMAND, mode, 0);
        selected(mode);
        if (relativeMouse != previous) {
            assert(pendingInput.size() == size + 1);
            assert((pendingInput.back() == InputPacket{5, Byte(relativeMouse)}));
        } else assert(pendingInput.size() == size);
        captured = window;
        pendingInput = {{3}};
        procedure(window, WM_MOUSEMOVE, 0, MAKELPARAM(0, 0));
        procedure(window, WM_LBUTTONDOWN, 0, MAKELPARAM(0, 0));
        procedure(window, WM_LBUTTONUP, 0, MAKELPARAM(0, 0));
        if (mode == relativeMode) {
            assert(pendingInput.size() == 3);
            check(1, 2, 1, 0);
            check(2, 2, 1, 0);
        } else {
            assert(pendingInput.size() == 5);
            check(1, 1, 0, 0);
            check(3, 1, 0, 0);
        }
        captured = nullptr;
    }
    DestroyWindow(window);
}

static void checkCursorEdges() {
    width = 1280;
    height = 720;
    HWND window = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 640, 480,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    assert(window);
    auto image = std::make_shared<CursorImage>(48, 48, 8, 12, std::vector<uint32_t>(48*48, 0xffffffff));
    relativeMouse = false;
    remoteCursor.latest = {image, std::nullopt};
    remoteCursor.refresh(window, true);
    assert(!remoteCursor.layer.image);

    // 捕获后无需等待板端回传位置。
    captured = window;
    pendingInput = {{1}};
    inputOffset = 0;
    RECT r = frameRect({0, 0, 640, 480}, width, height);
    for (LONG y : {60, 419}) for (LONG x : {0, 639}) {
        procedure(window, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
        assert(remoteCursor.layer.image == image);
        auto m = image->localTransform({x, y}, r);
        assert(m._11 == 0.5f && m._22 == 0.5f && m._31 == x-4 && m._32 == y-6);
        check(0, 1, x ? 1279 : 0, y == 60 ? 0 : 719);
    }
    captured = nullptr;
    remoteCursor.update(window);
    assert(!remoteCursor.layer.image);
    remoteCursor.latest.pos = POINT{100, 200};
    remoteCursor.refresh(window);
    assert(remoteCursor.layer.image == image);

    // 切到相对模式后，迟到的光标消息不能重新显示图层。
    procedure(window, WM_SYSCOMMAND, relativeMode, 0);
    assert(!remoteCursor.layer.image);
    remoteCursor.latest = {image, POINT{120, 210}};
    remoteCursor.refresh(window);
    assert(!remoteCursor.layer.image);
    procedure(window, WM_SYSCOMMAND, absoluteMode, 0);
    remoteCursor.refresh(window);
    assert(!remoteCursor.layer.image);
    remoteCursor.latest = {image, POINT{150, 230}};
    remoteCursor.refresh(window);
    assert(remoteCursor.layer.image == image);
    remoteCursor.close();
    DestroyWindow(window);
}

int main() {
    // 队首模拟已发送一部分的位移，不能改写它，也不能跨过按键合并。
    pendingInput.push_back({4, 0, 0, 3});
    inputOffset = 2;
    move(150, -20, MOUSE_MOVE_ABSOLUTE);
    move(0, 0);
    assert(pendingInput.size() == 1);
    for (int i = 0; i < 100; ++i) move(90, -25);
    event(nullptr, 2, true, 1);
    move(-1, 2);
    move(-32768, 32767);
    event(nullptr, 1, false, 10, 50);
    event(nullptr, 1, false, 20, 30);
    assert(pendingInput.size() == 6);
    check(0, 4, 3, 0);
    check(1, 4, 9000, -2500);
    check(2, 2, 1, 0);
    check(3, 4, -1, 2);
    check(4, 4, -32768, 32767);
    check(5, 1, 20, 30);
    move(65537, -65537);
    check(6, 4, 32767, -32768);
    check(7, 4, 32767, -32768);
    check(8, 4, 3, -1);

    // 在本机回环上验证三种握手对应的初始模式和标题栏菜单。
    WSADATA ws;
    assert(!WSAStartup(MAKEWORD(2, 2), &ws));
    SOCKET listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof addr;
    assert(!bind(listener, (sockaddr *)&addr, len) && !listen(listener, 1));
    assert(!getsockname(listener, (sockaddr *)&addr, &len));
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, 0);
    assert(!bind(udp, (sockaddr *)&addr, len));
    conn = socket(AF_INET, SOCK_STREAM, 0);
    assert(!connect(conn, (sockaddr *)&addr, len));
    SOCKET peer = accept(listener, nullptr, nullptr);
    assert(peer != INVALID_SOCKET);
    for (Byte version : {'4', '5', '6'}) {
        Byte header[26] = {'K', '3', 'R', version, 5, 0, 2, 208, 60, K3_H264};
        int size = version == '6' ? 26 : 18;
        assert(send(peer, (const char *)header, size, 0) == size);
        assert(handshake() && wan == (version != '4'));
        checkMouseMenu();
    }
    auto receive = [&](std::initializer_list<Byte> message) {
        assert(send(peer, (const char *)message.begin(), int(message.size()), 0) == int(message.size()));
        assert(receiveCursor(conn, message.size()));
    };
    auto &state = remoteCursor.latest;
    for (bool relative : {true, false}) {
        relativeMouse = relative;
        receive({2, 0, 0, 0, 7, 0, 0, 0, 8});
        receive({1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 255});
        assert(relativeMouse == relative && state.image && state.pos && state.pos->x == 7);
        receive({0});
        assert(relativeMouse == relative && !state.image && !state.pos);
    }
    closeStreams();
    closesocket(udp);
    closesocket(peer);
    closesocket(listener);
    WSACleanup();
    checkCursorEdges();
}
