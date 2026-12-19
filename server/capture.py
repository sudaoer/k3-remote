import os
from pathlib import Path
import signal
import socket
import subprocess as sp
import sys
import time

resolution, fps = sys.argv[1:]
vkms = os.environ.get("K3_VKMS", "1") == "1"
output_name = "Virtual-1" if vkms else "K3-REMOTE"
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
    elif uid == query("id", "-u", "sddm"):
        prefix = ["sudo", "-n", "runuser", "-u", "sddm", "-G", "video", "--"]
    else:
        raise RuntimeError("当前活动桌面不属于远控用户")
    labwc = sp.run(["pgrep", "-u", uid, "-x", "labwc"], capture_output=True, text=True)
    if labwc.returncode:
        return None
    pid = labwc.stdout.strip().splitlines()[0]
    command = prefix + ["env", "XDG_RUNTIME_DIR=/run/user/" + uid, "WAYLAND_DISPLAY=wayland-0"]
    if sp.run(command + ["wlr-randr"], stdout=sp.DEVNULL, timeout=3).returncode:
        return None
    return pid, command


def output(pid, command, op):
    with Path("output.py").open("rb") as script:
        return sp.check_output(command + ["python3", "-", op, pid, f"{resolution}@{fps}Hz", output_name],
                               stdin=script, timeout=6)


def capture_drm():
    connector = next(Path("/sys/devices/faux/vkms/drm").glob("card*/card*-Virtual-1"))
    card = "/dev/dri/" + connector.parent.name
    fallback = ("0 0 " + resolution.replace("x", " ") + "\n").encode()
    geometry = fallback
    os.write(3, geometry)
    active = None

    def configure():
        nonlocal active, geometry
        try:
            current = seat()
            layout = output(*current, "add" if current != active else "layout") if current else fallback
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
        configure()
        prime = active is not None
        # 图形会话传 DMA-BUF 描述符，TTY 通过管道传原始像素。
        if prime:
            source, sink = socket.socketpair(type=socket.SOCK_SEQPACKET)
            sink.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
            command = ["./k3-venc", resolution, fps]
        else:
            read_fd, write_fd = os.pipe()
            source, sink = os.fdopen(read_fd, "rb"), os.fdopen(write_fd, "wb")
            command = [
                "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "warning",
                "-f", "rawvideo", "-pixel_format", "bgr0", "-video_size", resolution,
                "-framerate", fps, "-i", "pipe:0", "-pix_fmt", "nv12",
                "-c:v", "h264_stcodec", "-b:v", "5M", "-g", fps,
                "-bf", "0", "-flush_packets", "1", "-f", "h264", "pipe:3"
            ]
        # 仅 DRM 读取进程需要 GETFB2 权限。
        with source, sink:
            reader = sp.Popen([
                "sudo", "-n", "systemd-run", "--quiet", "--wait", "--pipe", "--collect",
                "-p", f"User={os.getuid()}", "-p", "SupplementaryGroups=video",
                "-p", "AmbientCapabilities=CAP_SYS_ADMIN", "-p", "CapabilityBoundingSet=CAP_SYS_ADMIN",
                "-p", "NoNewPrivileges=yes", str(Path.cwd() / "k3-drm"), card, resolution, fps,
                *(["--prime"] if prime else [])
            ], stdin=sp.DEVNULL, stdout=sink)
            sink.close()
            encoder = sp.Popen(["sh", "-c", 'exec "$@" 3>&1 1>&2', "sh", *command], stdin=source)
            try:
                refresh = time.monotonic() + 2
                while not stopping:
                    time.sleep(.1)
                    if terminal.read_text() != previous:
                        active = None
                        break
                    if reader.poll() is not None or encoder.poll() is not None:
                        return
                    if time.monotonic() >= refresh:
                        configure()
                        if (active is not None) != prime:
                            break
                        refresh = time.monotonic() + 2
            finally:
                if prime:
                    source.shutdown(socket.SHUT_RD)
                else:
                    encoder.terminate()
                source.close()
                try:
                    encoder.wait(timeout=2)
                except sp.TimeoutExpired:
                    encoder.kill()
                    encoder.wait()
                reader.wait(timeout=4)


def capture_wayland(pid, command):
    encoder = None
    refresh = time.monotonic() + 2
    try:
        geometry = output(pid, command, "add")
        os.write(3, geometry)
        encoder = sp.Popen(command + [
            "sh", "-c", 'exec "$@" 3>&1 1>&2', "sh",
            "wf-recorder", "-D", "--no-dmabuf", "-o", output_name,
            "-c", "h264_stcodec", "-x", "nv12", "-r", fps, "-p", "b=5000000",
            "-p", f"g={fps}", "-b", "0", "-m", "h264", "-f", "pipe:3"])
        while not stopping and Path("/proc", pid).exists():
            if encoder.poll() is not None:
                time.sleep(.5)
                if not stopping and Path("/proc", pid).exists() and seat() == (pid, command):
                    raise RuntimeError("硬件编码进程已退出")
                break
            time.sleep(.2)
            if not stopping and Path("/proc", pid).exists() and time.monotonic() >= refresh:
                refresh = time.monotonic() + 2
                if seat() != (pid, command):
                    break
                current = output(pid, command, "layout")
                if geometry != current:
                    geometry = current
                    os.write(3, geometry)
    finally:
        if encoder is not None and encoder.poll() is None:
            encoder.terminate()
            try:
                encoder.wait(timeout=3)
            except sp.TimeoutExpired:
                encoder.kill()
                encoder.wait()
        if Path("/proc", pid).exists():
            output(pid, command, "remove")


signal.signal(signal.SIGTERM, stop)
if vkms:
    capture_drm()
    sys.exit()
while not stopping:
    active = seat()
    if active:
        try:
            capture_wayland(*active)
        except sp.CalledProcessError:
            if Path("/proc", active[0]).exists() and seat() == active:
                raise
    time.sleep(.2)
