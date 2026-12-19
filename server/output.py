from pathlib import Path
import json
import os
import signal
import subprocess
import sys
import tempfile
import time

NAME = sys.argv[4]
config = Path.home() / ".config/labwc/rc.xml"
pid = int(sys.argv[2])


def outputs():
    return json.loads(subprocess.check_output(["wlr-randr", "--json"]))


def present():
    return any(o["name"] == NAME for o in outputs())


def action(add):
    # labwc 通过快捷键调用显示输出动作，执行后恢复原配置。
    key, verb = ("F24", "Add") if add else ("F23", "Remove")
    binding = f'<keybind key="{key}"><action name="VirtualOutput{verb}" output_name="{NAME}"/></keybind>'
    config.parent.mkdir(parents=True, exist_ok=True)
    original = config.read_bytes() if config.exists() else None
    xml = original or b"<labwc_config><keyboard><default/></keyboard></labwc_config>"
    if b"</keyboard>" not in xml or config.is_symlink():
        raise RuntimeError("无法安全加载 labwc 键盘配置")
    patched = xml.replace(b"</keyboard>", binding.encode() + b"</keyboard>", 1)
    with tempfile.TemporaryDirectory(dir=config.parent) as directory:
        tmp = Path(directory) / "rc.xml"
        backup = Path(directory) / "original"
        tmp.write_bytes(patched)
        if original is not None:
            os.link(config, backup)
        tmp.replace(config)
        try:
            os.kill(pid, signal.SIGHUP)
            for _ in range(4):
                time.sleep(.2)
                subprocess.run(["wtype", "-k", key], check=True, timeout=2)
                time.sleep(.1)
                if present() == add:
                    return
            raise RuntimeError(f"labwc 无法执行 VirtualOutput{verb}")
        finally:
            if config.read_bytes() == patched:
                if original is None:
                    config.unlink()
                else:
                    backup.replace(config)
            os.kill(pid, signal.SIGHUP)


def layout():
    bounds = []
    remote = None
    for output in outputs():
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


if sys.argv[1] == "add":
    mode = sys.argv[3]
    option = "--custom-mode"
    if NAME == "Virtual-1":
        for _ in range(30):
            if any(o["name"] == NAME and o["enabled"] for o in outputs()):
                break
            time.sleep(.1)
        else:
            raise RuntimeError("labwc 未识别或未启用 VKMS 输出 Virtual-1")
        if mode.endswith("@60Hz"):
            option = "--mode"
    elif not present():
        action(True)
    subprocess.run(["wlr-randr", "--output", NAME, option, mode, "--scale", "1"], check=True)
    layout()
elif sys.argv[1] == "remove":
    if present():
        action(False)
else:
    layout()
