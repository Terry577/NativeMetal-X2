#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""CPU-only tests for x2-compare. No renderer, GPU, frameworks or host shim."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
WORK = HERE.parents[2] / ".build" / "compare-tests"
EXE = WORK / "x2-compare"


def image(w, h, f, scene, fmt):
    """Independent scalar reference. Evaluate the triangle at pixel centres."""
    rgb = ((31 + 17*f) % 256, (67 + 29*f) % 256, (113 + 43*f) % 256)
    if scene in ("same", "split") and f % 2:
        rgb = rgb[::-1]
    if fmt == "bgra":
        rgb = rgb[::-1]
    c0 = bytes((*rgb, 255))
    c1 = bytes((255 - rgb[0], 255 - rgb[1], 255 - rgb[2], 255))
    if scene == "hole":
        return c0 * (w*h)
    if scene == "blend":
        pixel = bytes((a+b+1)//2 for a, b in zip(c0, (0,255,0,255)))
        return pixel * (w*h)
    output = bytearray()
    for y in range(h):
        for x in range(w):
            if scene == "triangle":
                foreground = (x+0.5) + (y+0.5) < min(w, h)//2 + f % 11 + 0.25
            elif scene == "texture":
                foreground = (2*x//w + 2*y//h) % 2 == 1
            elif scene in ("same", "split"):
                foreground = x < 1 + (13*f + w//3) % (w-2)
            else:
                raise ValueError(scene)
            output.extend(c1 if foreground else c0)
    return output


class Comparison(unittest.TestCase):
    def setUp(self):
        WORK.mkdir(parents=True, exist_ok=True)

    def check_pixels(self, pixels, w=32, h=32, frames=1, scene="hole", fmt="rgba",
                     reason=None, usage=False, hold_pipe=False):
        with tempfile.TemporaryDirectory(dir=WORK) as td:
            root = Path(td)
            cmd = [EXE, str(w), str(h), str(frames), scene, fmt]
            with subprocess.Popen(cmd, cwd=root, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
                if hold_pipe:
                    # A failed first frame must cause exit even if no EOF or second frame arrives.
                    child.stdin.write(pixels)
                    child.stdin.flush()
                    try:
                        child.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        self.fail("comparison read beyond the failing frame")
                out, err = child.communicate(input=None if hold_pipe else pixels, timeout=15)
            log = err.decode()
            self.assertEqual(out, b"")
            self.assertEqual(child.returncode, 2 if usage else int(bool(reason)), log)
            if not reason:
                self.assertEqual(list(root.iterdir()), [])
                if usage:
                    self.assertIn("usage:", log)
                else:
                    self.assertIn("PASS compare", log)
                    self.assertIn(f"frames={frames} expected_frames={frames} pixels={w*h*frames} ", log)
                    self.assertIn("outside=0", log)
                return log
            self.assertIn("FAIL compare", log)
            folder, = root.iterdir()
            self.assertIn("failure_dir=" + folder.name, log)
            files = {p.name: p.read_bytes() for p in folder.iterdir()}
            self.assertLess(sum(map(len, files.values())), 200*1024)
            report = json.loads(files.pop("report.json"))
            self.assertEqual(report["reason"], reason)
            self.assertEqual((report["scene"], report["format"]), (scene, fmt))
            return log, report, files

    def test_all_scenes_and_both_byte_orders(self):
        for scene in ("triangle", "texture", "blend", "hole", "same", "split"):
            for fmt in ("rgba", "bgra"):
                with self.subTest(scene=scene, fmt=fmt):
                    data = b"".join(image(38, 34, f, scene, fmt) for f in range(13))
                    log = self.check_pixels(data, 38, 34, 13, scene, fmt)
                    self.assertIn("different=0 by_one=0 largest=0", log)

    def test_limits(self):
        self.check_pixels(image(2880, 1920, 0, "hole", "rgba"), 2880, 1920)
        self.check_pixels(b"".join(image(32, 32, f, "hole", "rgba") for f in range(1000)),
                          frames=1000)
        for options in ({"w": 30}, {"h": 33}, {"w": 35}, {"w": 2882}, {"h": 1922},
                        {"w": "32x"}, {"w": "4294967328"}, {"w": " 32"}, {"w": "-32"},
                        {"frames": 0}, {"frames": 1001}, {"scene": "clear"}, {"fmt": "argb"}):
            with self.subTest(options=options):
                self.check_pixels(b"", usage=True, **options)

    def test_first_pixel_wrong_order_and_early_exit(self):
        pixels = image(32, 32, 0, "hole", "rgba")
        log, report, files = self.check_pixels(pixels, frames=2, fmt="bgra",
                                               reason="pixel", hold_pipe=True)
        self.assertIn("first_mismatch frame=0 x=0 y=0 expected_rgba=1f4371ff actual_rgba=71431fff", log)
        self.assertIn("outside=1024", log)
        self.assertEqual(report["frame"], 0)
        self.assertEqual(files["expected.rgba"], pixels)
        self.assertEqual(files["actual.rgba"], image(32, 32, 0, "hole", "bgra"))
        self.assertEqual(files["delta.rgba"], bytes([82, 0, 82, 0]) * 1024)

    def test_wrong_frame(self):
        for scene in ("triangle", "same", "split"):
            with self.subTest(scene=scene):
                frame = image(32, 32, 0, scene, "rgba")
                log, report, _ = self.check_pixels(frame*2, frames=2, scene=scene, reason="pixel")
                self.assertEqual(report["frame"], 1)
                self.assertIn("first_mismatch frame=1 x=0 y=0", log)

    def test_exact_at_last_pixel_and_bounded_crop(self):
        w, h = 260, 150
        pixels = image(w, h, 0, "texture", "bgra")
        pixels[-1] -= 1
        log, report, files = self.check_pixels(pixels, w, h, scene="texture", fmt="bgra", reason="pixel")
        self.assertIn("different=1 by_one=1 largest=1 tolerance=0 outside=1", log)
        self.assertEqual([report[k] for k in ("x", "y", "crop_x", "crop_y")],
                         [w-1, h-1, w-128, h-128])
        self.assertEqual(files["delta.rgba"], bytes(128*128*4-1) + b"\x01")

    def test_blend_counts_and_first_outside_tolerance(self):
        pixels = bytearray([15, 161, 58, 254] * 1024)
        log = self.check_pixels(pixels, scene="blend")
        self.assertIn("different=1024 by_one=1024 largest=1 tolerance=1 outside=0", log)
        pixels[4*5] = 14
        pixels[4*9+3] = 253
        log, report, _ = self.check_pixels(pixels, scene="blend", reason="pixel")
        self.assertIn("first_difference frame=0 x=0 y=0", log)
        self.assertIn("first_mismatch frame=0 x=5 y=0", log)
        self.assertIn("different=1024 by_one=1022 largest=2 tolerance=1 outside=2", log)
        self.assertEqual(report["x"], 5)

    def test_dynamic_blend_independent_control_and_ack(self):
        raw = image(32,32,0,"blend","rgba")
        self.assertNotEqual(raw, image(32,32,1,"blend","rgba"))
        lower,upper = bytearray(raw),bytearray(raw)
        lower[0] -= 1
        upper[0] += 1
        with tempfile.TemporaryDirectory(dir=WORK) as td:
            def compare(action, pixels, code):
                p = subprocess.run([EXE,"32","32","1","blend","rgba"],cwd=td,input=pixels,
                    capture_output=True,timeout=10,env=dict(os.environ,NM_X2_FRAME_ACK="1",NM_X2_BLEND_REF=action))
                self.assertEqual(p.returncode,code,p.stderr)
                self.assertEqual(p.stdout,b"a" if not code else b"")
                return p.stderr
            compare("record",lower,0)
            self.assertIn(b"turnip_largest=1",compare("verify",raw,0))
            self.assertIn(b"turnip_mismatch frame=0 x=0 y=0",compare("verify",upper,1))
            control = Path(td)/"control.raw.gz"
            control.write_bytes(control.read_bytes()[:-10])
            self.assertIn(b"FAIL compare",compare("verify",raw,1))

    def test_truncation_and_trailing(self):
        raw = image(32, 32, 0, "hole", "rgba")
        _, report, files = self.check_pixels(raw + raw[:-1], frames=2, reason="short_read")
        self.assertEqual((report["frame"], report["bytes_read_in_frame"]), (1, 4095))
        self.assertEqual(files["stream-tail.raw"], raw[-257:-1])
        _, report, _ = self.check_pixels(b"", reason="short_read")
        self.assertEqual(report["bytes_read_in_frame"], 0)
        _, _, files = self.check_pixels(raw + b"\x00", reason="trailing_data")
        self.assertEqual(files["stream-tail.raw"], b"\x00")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", nargs="?", type=Path)
    args = parser.parse_args()
    WORK.mkdir(parents=True, exist_ok=True)
    if args.binary:
        EXE = args.binary.resolve()
    else:
        subprocess.run(["clang++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        HERE / "compare.cpp", "-lz", "-o", EXE], check=True, cwd=WORK,
                       env=dict(os.environ, TMPDIR=str(WORK), CLANG_MODULE_CACHE_PATH=str(WORK/"modules")))
    unittest.main(argv=[__file__], verbosity=2)
