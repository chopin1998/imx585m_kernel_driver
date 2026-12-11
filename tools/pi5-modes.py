#!/usr/bin/env python3
"""Smoke-test the idle RP1 camera graph. Leave it in full-frame SDR RAW12."""
import argparse
import json
from pathlib import Path
import re
import statistics
import subprocess
import tempfile


def run(*argv):
    p = subprocess.run(argv, check=True, timeout=10, capture_output=True, text=True)
    return p.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--media", required=True, help="RP1-CFE media device")
    parser.add_argument("--sensor", default="imx585 11-001a")
    args = parser.parse_args()
    def media(*argv):
        return run("media-ctl", "-d", args.media, *argv)

    subdev = media("-e", args.sensor).strip()
    video = media("-e", "rp1-cfe-csi2_ch0").strip()
    def ctrl(**kw):
        run("v4l2-ctl", "-d", subdev, "-c", ",".join(f"{k}={v}" for k, v in kw.items()))

    def configure(mode, roi=False):
        ctrl(sensor_readout_mode=mode)
        if roi:
            run("v4l2-ctl", "-d", subdev, "--set-subdev-selection=pad=0,target=crop,left=64,top=60,width=1280,height=960")
        desc = media("--get-v4l2", f'"{args.sensor}":0')
        code, w, h = re.search(r"fmt:(Y\d+_1X\d+)/(\d+)x(\d+)", desc).groups()
        w, h = int(w), int(h)
        for pad in (0, 4):
            media("-V", f'"csi2":{pad} [fmt:{code}/{w}x{h} field:none]')
        fourcc = {"Y10_1X10":"Y10P", "Y12_1X12":"Y12P", "Y16_1X16":"Y16 "}[code]
        run("v4l2-ctl", "-d", video, f"--set-fmt-video=width={w},height={h},pixelformat={fourcc}")
        desc = run("v4l2-ctl", "-d", video, "--get-fmt-video")
        stride = int(re.search(r"Bytes per Line\s*:\s*(\d+)", desc)[1])
        return w, h, stride, int(code[1:3])

    def sample(path, layout):
        w, h, stride, bits = layout
        run("v4l2-ctl", "-d", video, "--stream-mmap=4", "--stream-skip=8",
            "--stream-count=1", f"--stream-to={path}")
        data = path.read_bytes()
        if len(data) != h * stride:
            raise ValueError(f"bad frame size: {len(data)} != {h * stride}")
        vals = []
        for y in range(h//4, 3*h//4, 16):
            for x in range(w//4//4*4, 3*w//4, 16):
                i = y*stride + x*bits//8
                if bits == 16:
                    v = int.from_bytes(data[i:i+2], "big")
                elif bits == 12:
                    v = data[i]*16 + (data[i+2] & 15)
                else:
                    v = data[i]*4 + (data[i+4] & 3)
                vals.append(v)
        return round(statistics.median(vals), 1)

    media("-l", '"csi2":4 -> "rp1-cfe-csi2_ch0":0 [1]')
    failures = []
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "frame.raw"
        try:
            for mode, roi in [(0, False), (1, False), (2, False), (0, True), (3, False), (4, False)]:
                try:
                    layout = configure(mode, roi)
                    levels = []
                    for pattern, exposure in [(1, 200), (2, 200), (0, 100), (0, 1000)]:
                        ctrl(test_pattern=pattern, exposure=exposure)
                        levels.append(sample(path, layout))
                    print(json.dumps(dict(mode=mode, roi=roi, layout=layout, medians=levels)), flush=True)
                    if levels[1] <= levels[0] or levels[3] <= levels[2]:
                        failures.append((mode, roi, "check pattern and scene illumination"))
                except (ValueError, subprocess.SubprocessError) as exc:
                    failures.append((mode, roi, str(exc)))
                    print(failures[-1], flush=True)
        finally:
            ctrl(test_pattern=0, sensor_readout_mode=0)
            # A same-mode control write does not reset an existing SDR crop.
            run("v4l2-ctl", "-d", subdev, "--set-subdev-selection=pad=0,target=crop,left=0,top=20,width=3856,height=2180")
            configure(0)
    if failures:
        raise SystemExit(f"Needs investigation: {failures}")


if __name__ == "__main__":
    main()
