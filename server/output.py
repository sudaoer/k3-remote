import fcntl
import json
import os
from pathlib import Path
import subprocess
import sys
import time

NAME = "Virtual-1"
RUNTIME = Path(os.environ["XDG_RUNTIME_DIR"])


def outputs():
    return json.loads(subprocess.check_output(["wlr-randr", "--json"]))


def session_mode():
    try:
        with (RUNTIME / "k3-remote.mode").open() as mode:
            try:
                fcntl.flock(mode, fcntl.LOCK_SH | fcntl.LOCK_NB)
            except BlockingIOError:
                return mode.read()
    except FileNotFoundError:
        pass
    return None


def matches(output, mode):
    size, rate = mode.split("@")
    fps = int(rate.removesuffix("Hz"))
    # VKMS 的像素时钟取整会造成小幅刷新率偏差。
    return output["scale"] == 1 and any(
        m["current"] and f'{m["width"]}x{m["height"]}' == size
        and abs(m["refresh"] - fps) < 0.01
        for m in output["modes"])


def configure(mode, *, resume=False):
    # 登录脚本和采集进程可能同时发现新会话。
    with (RUNTIME / "k3-remote-output.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        applied = False
        deadline = time.monotonic() + 3
        while True:
            state = outputs()
            remote = next((o for o in state if o["name"] == NAME and o["enabled"]), None)
            # 切回桌面时，合成器可能仍报告目标模式，而 VKMS 还在显示 fbcon。
            if remote and (not resume or applied) and matches(remote, mode):
                return state
            if time.monotonic() >= deadline:
                raise RuntimeError(f"未能确认 {NAME} 显示模式 {mode}")
            if remote and not applied:
                subprocess.run(["wlr-randr", "--output", NAME, "--custom-mode", mode,
                                "--scale", "1"], check=True)
                applied = True
                continue
            time.sleep(.1)


def layout(state):
    bounds = []
    remote = None
    for output in state:
        if not output["enabled"]:
            continue
        mode = next(m for m in output["modes"] if m["current"])
        w, h = mode["width"], mode["height"]
        if str(output["transform"]).endswith(("90", "270")):
            w, h = h, w
        x, y = output["position"]["x"], output["position"]["y"]
        bounds.append((x, y, x + round(w/output["scale"]), y + round(h/output["scale"])))
        if output["name"] == NAME:
            remote = x, y
    if remote is None:
        raise RuntimeError("虚拟输出已断开")
    left, top = min(b[0] for b in bounds), min(b[1] for b in bounds)
    print(remote[0]-left, remote[1]-top, max(b[2] for b in bounds)-left, max(b[3] for b in bounds)-top)


if sys.argv[1] == "session":
    mode = session_mode()
    if mode:
        configure(mode)
        print(f"K3 远程桌面已确认 {NAME} {mode}，启动 LXQt")
elif sys.argv[1] in ("configure", "resume"):
    layout(configure(sys.argv[2], resume=sys.argv[1] == "resume"))
else:
    layout(outputs())
