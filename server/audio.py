import os
import struct
import subprocess as sp
import sys
import threading
import time

SINK = "k3_remote"
ERRORS = (OSError, sp.SubprocessError, ValueError)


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


def record(conn, pipe):
    pts = 0
    try:
        while len(data := pipe.read(960)) == 960:
            now = time.monotonic_ns() // 1000
            # 每包 240 个采样帧。按样本数推进，避免把进程调度抖动带入时间戳。
            pts += 5000
            if not now - 25000 <= pts <= now:
                pts = now - 5000
            conn.sendall(struct.pack(">QQ", pts, now) + data)
    except OSError:
        return


def stream_audio(conn, done):
    route = AudioRoute()
    try:
        while not done.is_set():
            if not os.path.exists(os.environ["XDG_RUNTIME_DIR"] + "/pulse/native") or not route.update():
                done.wait(1)
                continue
            with sp.Popen(["parec", "--device=" + SINK + ".monitor", "--raw", "--format=s16le",
                           "--rate=48000", "--channels=2", "--latency-msec=5"],
                          stdout=sp.PIPE) as proc:
                worker = threading.Thread(target=record, args=(conn, proc.stdout))
                worker.start()
                try:
                    while not done.wait(1):
                        if not worker.is_alive() or not route.update():
                            break
                finally:
                    proc.terminate()
                    worker.join()
    finally:
        route.close()
        conn.close()
