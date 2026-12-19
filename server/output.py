import json
import subprocess
import sys
import time

NAME = "Virtual-1"


def outputs():
    return json.loads(subprocess.check_output(["wlr-randr", "--json"]))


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


if sys.argv[1] == "configure":
    mode = sys.argv[2]
    for _ in range(30):
        if any(o["name"] == NAME and o["enabled"] for o in outputs()):
            break
        time.sleep(.1)
    else:
        raise RuntimeError("labwc 未识别或未启用 VKMS 输出 Virtual-1")
    option = "--mode" if mode.endswith("@60Hz") else "--custom-mode"
    subprocess.run(["wlr-randr", "--output", NAME, option, mode, "--scale", "1"], check=True)
layout()
