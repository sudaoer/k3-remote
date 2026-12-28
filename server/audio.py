import os
import socket
import struct
import subprocess as sp
import sys
import threading
import time

SINK = "k3_remote"
ERRORS = (OSError, sp.SubprocessError, ValueError)
send_lock = threading.Lock()


def send_packet(conn, data):
    # 音频和光标从两个线程写入同一条 TCP 连接，保持各自完整的消息边界。
    with send_lock:
        try:
            conn.sendall(data)
        except OSError:
            # 部分写入后不能继续复用这条字节流。
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            raise


def query(*args):
    return sp.check_output(args, text=True, timeout=2, env={**os.environ, "LC_ALL": "C"}).strip()


def pactl(*args):
    return query("pactl", *args)


def devices(kind):
    entries = dict(line.split()[:2] for line in pactl("list", "short", kind).splitlines())
    # 创建虚拟声卡后，PipeWire 会撤销临时的占位输出。
    if kind == "sinks":
        return {i: name for i, name in entries.items() if name != "auto_null"}
    return entries


def attempt(*args):
    try:
        pactl(*args)
    except ERRORS as exc:
        print(exc, file=sys.stderr)


class AudioRoute:
    def __init__(self):
        self.module = None
        self.default = None
        self.automatic = False
        self.original = {}
        self.unmute = set()

    def update(self):
        try:
            names = devices("sinks")
            default = pactl("get-default-sink")
            if SINK not in names.values():
                self.module = None
                self.default = default if default in names.values() else None
                key = "default.configured.audio.sink"
                self.automatic = key not in query("pw-metadata", "-n", "default", "0", key)
                self.original = {i: names[s] for i, s in devices("sink-inputs").items() if s in names}
                self.module = pactl("load-module", "module-null-sink", "sink_name=" + SINK,
                                    "rate=48000", "channels=2", "sink_properties=device.description=K3_Remote")
                names = devices("sinks")
            elif self.module is None:
                return False
            # 应用可显式选择本地输出，迁移这些流之前先静音。
            for name in names.values():
                if name != SINK and pactl("get-sink-mute", name) == "Mute: no":
                    pactl("set-sink-mute", name, "1")
                    self.unmute.add(name)
            if default != SINK:
                pactl("set-default-sink", SINK)
            for i, s in devices("sink-inputs").items():
                if names.get(s) != SINK:
                    attempt("move-sink-input", i, SINK)
            return True
        except ERRORS as exc:
            print(exc, file=sys.stderr)
            return False

    def close(self):
        # PipeWire 重启后可能把同一编号分配给别的模块。
        try:
            if self.module is not None:
                modules = pactl("list", "short", "modules").splitlines()
                if not any(line.split()[:2] == [self.module, "module-null-sink"] and
                           "sink_name=" + SINK in line.split() for line in modules):
                    self.module = None
        except ERRORS as exc:
            print(exc, file=sys.stderr)
            self.module = None
        if self.module is not None:
            try:
                available = set(devices("sinks").values())
                if self.default in available:
                    attempt("set-default-sink", self.default)
                for i in devices("sink-inputs"):
                    target = self.original.get(i, self.default)
                    if target in available:
                        attempt("move-sink-input", i, target)
            except ERRORS as exc:
                print(exc, file=sys.stderr)
            attempt("unload-module", self.module)
            self.module = None
            if self.automatic:
                try:
                    query("wpctl", "clear-default", "0")
                except ERRORS as exc:
                    print(exc, file=sys.stderr)
        for name in self.unmute:
            attempt("set-sink-mute", name, "0")
        self.unmute.clear()


class OpusEncoder:
    def __init__(self, token=None):
        import ctypes

        self.lib = lib = ctypes.CDLL("libopus.so.0")
        self.state = ctypes.create_string_buffer(lib.opus_encoder_get_size(2))
        self.buffer = ctypes.create_string_buffer(550 if token else 1275)
        self.token = token
        self.number = 0
        self.backup = b""
        self.previous = 0
        lookahead = ctypes.c_int()
        # libopus 的 OPUS_APPLICATION_RESTRICTED_LOWDELAY、SET_BITRATE 和 GET_LOOKAHEAD。
        if (lib.opus_encoder_init(self.state, 48000, 2, 2051) or
                lib.opus_encoder_ctl(self.state, 4002, 96000) or
                lib.opus_encoder_ctl(self.state, 4027, ctypes.byref(lookahead))):
            raise RuntimeError("无法初始化 Opus 编码器")
        self.delay = lookahead.value * 1000 // 48

    def packet(self, data, pts):
        # 持续静音停发后，编解码器从相同的状态恢复。
        if self.previous and not 0 < pts - self.previous <= 15000:
            self.backup = b""
            if self.lib.opus_encoder_ctl(self.state, 4028):  # OPUS_RESET_STATE
                raise RuntimeError("无法重置 Opus 编码器")
        self.previous = pts
        size = self.lib.opus_encode(self.state, data, 480, self.buffer, len(self.buffer))
        if size <= 0:
            raise RuntimeError(f"Opus 编码失败，错误码 {size}")
        sent = time.monotonic_ns() // 1000
        record = struct.pack(">QQH", pts - self.delay, sent, size) + self.buffer[:size]
        if not self.token:
            return record
        # 视频时间戳 0 标识音频。附上前一个连续包，下一包到达时可补回单个缺包。
        self.number = (self.number + 1) & 0xffffffff
        data = struct.pack(">QQI", self.token, 0, self.number) + record + self.backup
        self.backup = record
        return data


def record(conn, pipe, opus):
    pts = 0
    period = 10000 if opus else 5000
    size = period * 48 * 4 // 1000
    silence = bytes(size)
    zeros = 0
    try:
        while len(data := pipe.read(size)) == size:
            now = time.monotonic_ns() // 1000
            # 按样本数推进，避免把进程调度抖动带入时间戳。
            pts += period
            if not now - 25000 <= pts <= now:
                pts = now - period
            if opus:
                zeros = zeros + 1 if data == silence else 0
                if zeros > 10:
                    continue
                packet = opus.packet(data, pts)
                if opus.token:
                    try:
                        conn.send(packet, socket.MSG_DONTWAIT)
                    except BlockingIOError:
                        continue
                else:
                    send_packet(conn, packet)
            else:
                send_packet(conn, struct.pack(">QQ", pts, now) + data)
    except OSError:
        return


def stream_audio(conn, done, wan=False, token=None):
    route = AudioRoute()
    try:
        opus = OpusEncoder(token) if wan else None
        while not done.is_set():
            if not os.path.exists(os.environ["XDG_RUNTIME_DIR"] + "/pulse/native") or not route.update():
                done.wait(1)
                continue
            with sp.Popen(["parec", "--device=" + SINK + ".monitor", "--raw", "--format=s16le",
                           "--rate=48000", "--channels=2", "--latency-msec=5"],
                          stdout=sp.PIPE) as proc:
                worker = threading.Thread(target=record, args=(conn, proc.stdout, opus))
                worker.start()
                try:
                    while not done.wait(1):
                        if not worker.is_alive() or not route.update():
                            break
                finally:
                    proc.terminate()
                    # PipeWire 中断与网络阻塞同时发生时，仍能响应会话退出。
                    while worker.is_alive() and not done.is_set():
                        worker.join(.1)
                    if worker.is_alive() and not token:
                        try:
                            conn.shutdown(socket.SHUT_WR)
                        except OSError:
                            pass
                    worker.join()
    finally:
        route.close()
