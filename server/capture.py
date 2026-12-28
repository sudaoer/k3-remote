import fcntl
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess as sp
import sys
import time
import threading

from audio import send_packet, stream_audio
from k3_cursor import cursor_session, pointer_session

resolution, fps, codec, *rates = sys.argv[1:]
stopping = False

def stop(*_):
    global stopping
    stopping = True


def query(*args):
    return sp.check_output(args, text=True, timeout=3).strip()


def seat():
    session = query("loginctl", "show-seat", "seat0", "-p", "ActiveSession", "--value")
    if not session:
        return None
    try:
        if query("loginctl", "show-session", session, "-p", "Type", "--value") != "wayland":
            return None
        uid = query("loginctl", "show-session", session, "-p", "User", "--value")
    except sp.CalledProcessError:
        return None
    if uid == str(os.getuid()):
        prefix = []
        # 按 Wayland 套接字选择合成器，避免误选嵌套会话。
        with socket.socket(socket.AF_UNIX) as display:
            display.settimeout(2)
            try:
                display.connect(os.path.join(os.environ["XDG_RUNTIME_DIR"], "wayland-0"))
            except (FileNotFoundError, ConnectionRefusedError, TimeoutError):
                return None
            pid, user, _ = struct.unpack("iII", display.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12))
            if user != os.getuid():
                return None
    elif uid == query("id", "-u", "sddm"):
        prefix = ["sudo", "-n", "runuser", "-u", "sddm", "-G", "video", "--"]
        labwc = sp.run(["pgrep", "-u", uid, "-x", "labwc"], capture_output=True, text=True)
        if labwc.returncode:
            return None
        pid = labwc.stdout.strip().splitlines()[0]
    else:
        raise RuntimeError("当前活动桌面不属于远控用户")
    command = prefix + ["env", "XDG_RUNTIME_DIR=/run/user/" + uid, "WAYLAND_DISPLAY=wayland-0"]
    if sp.run(command + ["wlr-randr"], stdout=sp.DEVNULL, timeout=3).returncode:
        return None
    cursor = Path(os.environ["XDG_RUNTIME_DIR"]) / "k3-remote.cursor"
    independent = uid == str(os.getuid()) and cursor.is_file() and cursor.read_text() == session
    return pid, command, independent, uid == str(os.getuid())


def output(command, op):
    with Path("output.py").open("rb") as script:
        return sp.check_output(command + ["python3", "-", op, f"{resolution}@{fps}Hz"],
                               stdin=script, timeout=6)


def tty_size():
    fb = next(f for f in Path("/sys/class/graphics").glob("fb[0-9]*")
              if (f / "name").read_text().strip() == "vkmsdrmfb")
    return (fb / "virtual_size").read_text().strip().replace(",", "x")


def send_cursor(data):
    if not stopping:
        send_packet(media, struct.pack(">QQH", 0, len(data), 0) + data)


def send_lock(data):
    # 输入端先切换模式，过滤另一种模式下仍在途的移动。
    os.write(3, data)
    send_cursor(data)


def capture_drm():
    connector = next(Path("/sys/devices/faux/vkms/drm").glob("card*/card*-Virtual-1"))
    card = "/dev/dri/" + connector.parent.name
    pixels = resolution.replace("x", " ")
    fallback = f"0 0 {pixels} {pixels}\n".encode()
    geometry = fallback
    os.write(3, geometry)
    active = None
    resume = False

    def configure(*, opening=False):
        nonlocal active, geometry, resume
        try:
            current = seat()
            # 等独立光标会话锁定合成后再提交模式，让静止的全屏窗口也更新首帧。
            if opening and current and current[2] and rates:
                active = current
                resume = True
                return
            if current:
                op = "configure" if current != active else "layout"
                layout = output(current[1], "resume" if resume else op)
                resume = False
            else:
                layout = fallback
            active = current
        except (sp.CalledProcessError, sp.TimeoutExpired):
            active = None
            return
        if layout != geometry:
            os.write(3, layout)
            geometry = layout

    terminal = Path("/sys/class/tty/tty0/active")
    while not stopping:
        previous = terminal.read_text()
        configure(opening=True)
        graphical = active is not None
        session = active
        cursor_active = graphical and session[2]
        compositor = session[0] if graphical and session[3] else None
        size = resolution if graphical else tty_size()
        source, sink = socket.socketpair(type=socket.SOCK_SEQPACKET)
        sink.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
        # 仅 DRM 读取进程需要 GETFB2 权限。
        with (source, sink, cursor_session(cursor_active, send_cursor if rates else None) as cursor,
              pointer_session(compositor, send_lock) as wait_pointer):
            if cursor and rates:
                configure()
                if active != session:
                    continue
            reader = sp.Popen([
                "sudo", "-n", "systemd-run", "--quiet", "--wait", "--pipe", "--collect",
                "-p", f"User={os.getuid()}", "-p", "SupplementaryGroups=video",
                "-p", "AmbientCapabilities=CAP_SYS_ADMIN", "-p", "CapabilityBoundingSet=CAP_SYS_ADMIN",
                "-p", "NoNewPrivileges=yes", str(Path.cwd() / "k3-drm"), card, size, fps,
                *([] if graphical else ["--tty"])
            ], stdin=sp.DEVNULL, stdout=sink)
            sink.close()
            # 编码器的 fd 3 发送视频，fd 4 接收会话进程测得的采集至解码回执延迟。
            encoder = sp.Popen(["sh", "-c", 'exec "$@" 4>&3 3>&1 1>&2', "sh",
                                "./k3-venc", size, fps, codec, *rates],
                               stdin=source, pass_fds=(3, 5) if len(rates) == 3 else (3,))
            try:
                refresh = time.monotonic() + 2
                while not stopping:
                    if not wait_pointer() or terminal.read_text() != previous:
                        active = None
                        resume = True
                        break
                    if reader.poll() is not None or encoder.poll() is not None:
                        return
                    if cursor and not cursor.is_alive():
                        if seat() == session:
                            return
                        active = None
                        resume = True
                        break
                    if time.monotonic() >= refresh:
                        configure()
                        if active != session:
                            break
                        refresh = time.monotonic() + 2
            finally:
                source.shutdown(socket.SHUT_RD)
                source.close()
                try:
                    encoder.wait(timeout=2)
                except sp.TimeoutExpired:
                    encoder.kill()
                    encoder.wait()
                reader.wait(timeout=4)
            # 异常退出可能只发送了半帧，不能在该字节流上继续拼接新终端的画面。
            if rates and encoder.returncode:
                return


signal.signal(signal.SIGTERM, stop)
os.environ["XDG_RUNTIME_DIR"] = f"/run/user/{os.getuid()}"
mode_file = Path(os.environ["XDG_RUNTIME_DIR"]) / "k3-remote.mode"
pending = mode_file.with_suffix(".mode.tmp")
done = threading.Event()
media = socket.socket(fileno=4)
if rates:
    media.settimeout(3)
token = int(rates[2], 16) if len(rates) == 3 else None
datagram = socket.socket(fileno=5) if token else None
audio = threading.Thread(target=stream_audio, args=(datagram or media, done, bool(rates), token))
audio.start()
try:
    with pending.open("w") as mode:
        mode.write(f"{resolution}@{fps}Hz")
        mode.flush()
        # 仅在本次串流存活期间向登录会话公布模式。
        fcntl.flock(mode, fcntl.LOCK_EX)
        pending.replace(mode_file)
        capture_drm()
finally:
    done.set()
    mode_file.unlink(missing_ok=True)
    audio.join()
    media.close()
    if datagram:
        datagram.close()
