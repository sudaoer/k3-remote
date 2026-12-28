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

static void checkCursorEdges() {
    width = 1280;
    height = 720;
    HWND window = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 640, 480,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    assert(window);
    auto image = std::make_shared<CursorImage>(48, 48, 8, 12, std::vector<uint32_t>(48*48, 0xffffffff));
    remoteCursor.latest = {image, std::nullopt};
    remoteCursor.refresh(window, true);
    assert(!remoteCursor.layer.image);

    // 捕获后无需等待远端位置。热点可到达四角，图像超出的部分交给图层裁剪。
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

    // 用本机 TCP 回环验证锁定状态独立于光标隐藏、换形和位置。
    WSADATA ws;
    assert(!WSAStartup(MAKEWORD(2, 2), &ws));
    SOCKET listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof addr;
    assert(!bind(listener, (sockaddr *)&addr, len) && !listen(listener, 1));
    assert(!getsockname(listener, (sockaddr *)&addr, &len));
    SOCKET peer = socket(AF_INET, SOCK_STREAM, 0);
    assert(!connect(peer, (sockaddr *)&addr, len));
    SOCKET input = accept(listener, nullptr, nullptr);
    assert(input != INVALID_SOCKET);
    auto receive = [&](std::initializer_list<Byte> message) {
        assert(send(peer, (const char *)message.begin(), int(message.size()), 0) == int(message.size()));
        assert(receiveCursor(input, message.size()));
    };
    auto &state = remoteCursor.latest;
    receive({0});
    assert(!state.locked);
    receive({3});
    receive({0});
    assert(state.locked);
    receive({2, 0, 0, 0, 7, 0, 0, 0, 8});
    receive({1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 255});
    assert(state.locked && state.image && state.pos);
    receive({4});
    assert(!state.locked && state.image && state.pos->x == 7);
    receive({3});
    remoteCursor.unlock();
    assert(!state.locked);
    closesocket(input);
    closesocket(peer);
    closesocket(listener);
    WSACleanup();
    checkCursorEdges();
}
