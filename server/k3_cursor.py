# K3-Remote
"""监视应用指针锁定、采集独立光标和控制软件光标合成。"""

from collections.abc import Callable, Iterator
from contextlib import contextmanager
from itertools import count
import mmap
import os
import select
import socket
import struct
import sys
import threading
import time


@contextmanager
def pointer_session(pid: int | None, send: Callable[[bytes], None]) -> Iterator[Callable[[], bool]]:
    locked = False

    def update(state: bool) -> None:
        nonlocal locked
        if locked != state:
            locked = state
            send(b"\3" if locked else b"\4")

    def wait() -> bool:
        if not select.select([conn], [], [], .1)[0]:
            return True
        state = conn.recv(1)
        update(state == b"\1")
        return bool(state)

    def idle() -> bool:
        time.sleep(.1)
        return True

    if pid is None:
        yield idle
        return
    with socket.socket(socket.AF_UNIX) as conn:
        conn.settimeout(2)
        try:
            conn.connect(os.path.join(os.environ["XDG_RUNTIME_DIR"], f"k3-remote.pointer-{pid}"))
        except (FileNotFoundError, ConnectionRefusedError, TimeoutError):
            yield idle
            return
        try:
            yield wait
        finally:
            update(False)


def words(*args: int) -> bytes:
    return struct.pack(f"={len(args)}I", *args)


def string(name: bytes) -> bytes:
    size = len(name) + 1
    return words(size) + name.ljust((size + 3) & ~3, b"\0")


def packet(obj: int, op: int, data: bytes) -> bytes:
    return words(obj, ((len(data) + 8) << 16) | op) + data


def crop(w: int, h: int, hx: int, hy: int, pixels: mmap.mmap | bytes, fmt: int) -> bytes:
    if not (0 <= hx < w <= 512 and 0 <= hy < h <= 512 and len(pixels) == w*h*4):
        raise ValueError("光标尺寸或热点越界")
    a = pixels[3::4]
    first = len(a) - len(a.lstrip(b"\0"))
    if first == len(a):
        return b"\0"
    top = min(hy, first // w)
    bottom = max(hy, (len(a.rstrip(b"\0")) - 1) // w)
    left, right = hx, hx + 1
    for y in range(top, bottom + 1):
        row = a[w*y:w*(y+1)]
        left = min(left, w - len(row.lstrip(b"\0")))
        right = max(right, len(row.rstrip(b"\0")))
    if right - left > 256 or bottom - top + 1 > 256:
        raise ValueError("实际光标图像过大")
    head = struct.pack(">B4H", 1, right-left, bottom-top+1, hx-left, hy-top)
    data = b"".join(pixels[4*(w*y+left):4*(w*y+right)] for y in range(top, bottom+1))
    if fmt == ABGR:
        bgra = bytearray(data)
        bgra[0::4], bgra[2::4] = data[2::4], data[0::4]
        return head + bgra
    return head + data


SOURCE = b"ext_output_image_capture_source_manager_v1"
CAPTURE = b"ext_image_copy_capture_manager_v1"
ABGR = 0x34324241


class Display:
    def __init__(self, conn: socket.socket, output_name: bytes, emit: Callable[[bytes], None]):
        self.conn = conn
        self.ids = count(3)
        self.free: list[int] = []
        self.watcher = self.images = self.seat = self.pointer = 0
        self.entered = False
        self.locking = False
        self.emit = emit
        self.location = (0, 0)
        self.displayed = b""
        self.size = (0, 0)
        self.fmt = -1
        self.complete = False
        self.deadline = time.monotonic() + 2
        wanted = {b"wl_output": 4, b"wl_seat": 2, b"wl_shm": 1, SOURCE: 1, CAPTURE: 1}
        bound: dict[int, bytes] = {}
        self.send(1, 1, 2)  # wl_display.get_registry
        for obj, op, data in self.synced():
            if obj != 2 or op != 0:
                continue
            name, size = struct.unpack_from("=II", data)
            kind = data[8:8+size-1]
            if kind not in wanted or wanted[kind] > struct.unpack_from("=I", data, len(data)-4)[0]:
                continue
            num = self.allocate()
            bound[num] = kind
            self.conn.sendall(packet(2, 0, words(name)+string(kind)+words(wanted[kind], num)))
        names = {kind: num for num, kind in bound.items()}
        output = seat = 0
        pointers: set[int] = set()
        for obj, op, data in self.synced():
            if bound.get(obj) == b"wl_output" and op == 4 and data == string(output_name):
                output = obj
            if bound.get(obj) == b"wl_seat":
                if op == 1 and data == string(b"seat0"):
                    seat = obj
                if op == 0 and struct.unpack("=I", data)[0] & 1:
                    pointers.add(obj)
        if not output or CAPTURE not in names or SOURCE not in names:
            raise ValueError("输出或图像复制协议不可用")
        self.source = self.new(names[SOURCE], 0, output)
        self.manager = names[CAPTURE]
        self.shm = names.get(b"wl_shm", 0)
        self.seat = seat
        self.pointer = self.new(seat, 0) if seat in pointers else 0

    def allocate(self) -> int:
        return self.free.pop() if self.free else next(self.ids)

    def send(self, obj: int, op: int, *args: int) -> None:
        self.conn.sendall(packet(obj, op, words(*args)))

    def new(self, obj: int, op: int, *args: int) -> int:
        num = self.allocate()
        self.send(obj, op, num, *args)
        return num

    def recv(self, length: int) -> bytes:
        data = self.conn.recv(length)
        while len(data) < length:
            more = self.conn.recv(length-len(data))
            if not more:
                raise EOFError("Wayland 连接已关闭")
            data += more
        return data

    def event(self) -> tuple[int, int, bytes]:
        if self.deadline:
            remaining = self.deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("等待合成器响应超时")
            self.conn.settimeout(remaining)
        elif self.conn.gettimeout() is not None:
            self.conn.settimeout(None)
        obj, header = struct.unpack("=II", self.recv(8))
        size, op = header >> 16, header & 65535
        if size < 8 or size % 4:
            raise ValueError("Wayland 报文长度无效")
        data = self.recv(size-8)
        if obj == 1 and op == 0:
            raise RuntimeError("Wayland 协议错误")
        if obj == 1 and op == 1:
            self.free.append(struct.unpack("=I", data)[0])
        if obj == self.seat and op == 0:
            available = bool(struct.unpack("=I", data)[0] & 1)
            if not available and self.pointer:
                self.pointer = 0
                if not self.locking:
                    raise ValueError("指针已断开")
            if available and not self.pointer:
                self.pointer = self.new(self.seat, 0)
                if self.locking and not self.watcher:
                    self.watcher = self.new(self.manager, 1, self.source, self.pointer)
        if obj == self.watcher:
            if op in (0, 1):
                self.entered = op == 0
            if op == 2:
                self.location = struct.unpack("=ii", data)
                if self.displayed[:1] == b"\1":
                    self.emit(struct.pack(">Bii", 2, *self.location))
        if obj == self.images:
            if op == 0:
                self.size = struct.unpack("=II", data)
                self.complete = False
                self.fmt = -1
            if op == 1:
                fmt, = struct.unpack("=I", data)
                if fmt in (0, ABGR):
                    self.fmt = fmt
            if op == 4:
                self.complete = True
            if op == 5:
                raise ValueError("光标图像会话已停止")
        return obj, op, data

    def synced(self) -> Iterator[tuple[int, int, bytes]]:
        done = self.new(1, 0)
        while True:
            event = self.event()
            if event[0] == done:
                return
            yield event

    def hotspot(self) -> tuple[int, int] | None:
        # 图像完成时从当前光标源取得完整热点快照。
        cursor = self.new(self.manager, 1, self.source, self.pointer)
        entered = False
        xy = (0, 0)
        for obj, op, data in self.synced():
            if obj != cursor:
                continue
            if op in (0, 1):
                entered = op == 0
            elif op == 3:
                xy = struct.unpack("=ii", data)
        self.send(cursor, 0)
        return xy if entered else None

    def show(self, shape: bytes) -> None:
        if shape != self.displayed:
            if shape[:1] == b"\1" and self.displayed[:1] != b"\1":
                self.emit(struct.pack(">Bii", 2, *self.location))
            self.emit(shape)
            self.displayed = shape

    def lock(self) -> None:
        self.locking = True
        self.deadline = time.monotonic() + 2
        session = self.new(self.manager, 0, self.source, 1)  # PAINT_CURSORS
        if self.pointer and not self.watcher:
            self.watcher = self.new(self.manager, 1, self.source, self.pointer)
        sync = self.new(1, 0)
        active = False
        while True:
            try:
                obj, op, _ = self.event()
            except TimeoutError as exc:
                raise RuntimeError("未能确认软件光标锁生效") from exc
            if obj == session and op == 5:
                raise RuntimeError("合成光标会话已停止")
            if obj == sync:
                sync = 0
            if not sync and not self.entered and not active:
                self.deadline = 0
                active = True
                self.show(b"\0")
            if active and self.entered:
                raise RuntimeError("当前桌面有其他采集会话占用光标")

    @contextmanager
    def buffer(self, w: int, h: int, fmt: int) -> Iterator[tuple[int, mmap.mmap]]:
        if not (0 < w <= 512 and 0 < h <= 512 and fmt in (0, ABGR)):
            raise ValueError("不支持的光标缓冲区")
        length = w*h*4
        pool = self.allocate()
        fd = os.memfd_create("cursor")
        try:
            os.ftruncate(fd, length)
            # wl_shm.create_pool 通过 SCM_RIGHTS 接收缓冲区描述符。
            req = packet(self.shm, 0, words(pool, length))
            sent = self.conn.sendmsg([req], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, words(fd))])
            if sent < len(req):
                self.conn.sendall(req[sent:])
            mapping = mmap.mmap(fd, length, access=mmap.ACCESS_READ)
        finally:
            os.close(fd)
        with mapping:
            buffer = self.new(pool, 0, 0, w, h, w*4, fmt)
            self.send(pool, 1)
            try:
                yield buffer, mapping
            finally:
                self.send(buffer, 0)

    def acquire(self, w: int, h: int, fmt: int) -> None:
        with self.buffer(w, h, fmt) as (buffer, mapping):
            while self.entered and self.complete and self.size == (w, h) and self.fmt == fmt:
                frame = self.new(self.images, 0)
                self.send(frame, 1, buffer)
                self.send(frame, 2, 0, 0, w, h)
                self.send(frame, 3)
                try:
                    while self.entered:
                        obj, op, data = self.event()
                        if obj != frame:
                            continue
                        if op == 0 and data != words(0):
                            raise ValueError("不支持旋转的光标")
                        if op == 4:
                            if data == words(1) and (w, h) != self.size:
                                return
                            raise ValueError("读取光标图像失败")
                        if op == 3:
                            xy = self.hotspot()
                            if xy and self.entered:
                                self.show(crop(w, h, *xy, mapping, fmt))
                                self.deadline = 0
                            break
                finally:
                    self.send(frame, 0)

    def watch(self) -> None:
        if not self.shm or not self.pointer:
            raise ValueError("图形会话尚无指针或共享内存")
        # 保持 Virtual-1 合成，防止全屏应用的缓冲区绕过合成器直接送显。
        # 不设置 PAINT_CURSORS，独立光标仍由下方的光标会话采集。
        output = self.new(self.manager, 0, self.source, 0)
        for obj, op, _ in self.synced():
            if obj == output and op == 5:
                raise ValueError("输出采集会话已停止")
        self.show(b"\0")
        while True:
            self.deadline = 0
            self.watcher = self.new(self.manager, 1, self.source, self.pointer)
            while not self.entered:
                self.event()
            self.deadline = time.monotonic() + 2
            # 先处理输出切换时可能紧随 enter 到达的 leave。
            for _ in self.synced():
                pass
            if not self.entered:
                self.send(self.watcher, 0)
                self.watcher = 0
                continue
            self.complete = False
            self.images = self.new(self.watcher, 1)
            try:
                while self.entered:
                    if self.complete:
                        self.acquire(*self.size, self.fmt)
                    else:
                        self.event()
            finally:
                self.send(self.images, 1)
                self.send(self.watcher, 0)
                self.images = 0
                self.watcher = 0
                self.entered = False
                self.show(b"\0")


@contextmanager
def cursor_session(enabled: bool, send: Callable[[bytes], None] | None) -> Iterator[threading.Thread | None]:
    if not enabled:
        yield None
        return
    ready = threading.Event()
    closing = threading.Event()

    def emit(data: bytes) -> None:
        if send:
            send(data)
        ready.set()

    with socket.socket(socket.AF_UNIX) as conn:
        conn.settimeout(2)
        conn.connect(os.path.join(os.environ["XDG_RUNTIME_DIR"], "wayland-0"))
        display = Display(conn, b"Virtual-1", emit)

        def run() -> None:
            try:
                if send:
                    try:
                        display.watch()
                    except (ValueError, TimeoutError) as exc:
                        print(exc, file=sys.stderr)
                display.lock()
            except (OSError, EOFError, RuntimeError, ValueError) as exc:
                if not closing.is_set():
                    print(exc, file=sys.stderr)
            finally:
                ready.set()

        worker = threading.Thread(target=run)
        worker.start()
        try:
            if not ready.wait(3) or not worker.is_alive():
                raise RuntimeError("未能初始化光标会话")
            yield worker
        finally:
            closing.set()
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            worker.join()
            if send:
                send(b"\0")
