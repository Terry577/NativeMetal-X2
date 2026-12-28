#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Reproduce the Adreno X2-85 PM4 host checks without a GPU or OS plug-in."""

import argparse
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET


REPO = Path(__file__).resolve().parents[3]
PM4 = REPO / "cpp/pm4-a740"
WORK = REPO.parent
BUILD = WORK / ".build"
OUT = BUILD / "pm4"
LOGS = BUILD / "logs"


def captured_registers(captures):
    """Count every actual PKT4 and CP_CONTEXT_REG_BUNCH write after replay."""
    used = set()
    for path in captures.glob("*.pm4"):
        words = [w for w, in struct.iter_unpack("<I", path.read_bytes())]
        i = 0
        while i < len(words):
            h = words[i]
            i += 1
            if (h >> 28) == 4:
                count, reg = h & 0x7f, (h >> 8) & 0x7ffff
                used.update(range(reg, reg + count))
            elif (h >> 28) == 7:
                count = h & 0x3fff
                if (h >> 16) & 0x7f == 0x5c:
                    used.update(words[i:i+count:2])
            else:
                raise SystemExit(f"Unexpected packet header {h:08x} in {path}")
            i += count
    return used


def audit_registers(xml, tests, env, captures):
    """Expand Mesa register arrays and 64-bit pairs for the A8XX chip variant."""
    registers = {}

    def collect(node, base=0, prefix=""):
        if node.get("variants") not in (None, "A7XX-", "A8XX", "A8XX-"):
            return
        tag = node.tag.rsplit("}", 1)[-1]
        if tag not in ("reg32", "reg64", "array"):
            return
        offset = base + int(node.get("offset"), 0)
        name = prefix + node.get("name", "")
        if tag == "array":
            for i in range(int(node.get("length"), 0)):
                start = offset + i * int(node.get("stride"), 0)
                slot = f"{name}[{i}]"
                if len(node) == 0:
                    registers[start] = slot
                for member in node:
                    collect(member, start, slot + ".")
        else:
            registers[offset] = name
            if tag == "reg64":
                registers[offset + 1] = name + "_HI"

    for node in ET.parse(xml).find('.//{*}domain[@name="A6XX"]'):
        collect(node)
    offsets = subprocess.check_output([tests, "--x2-85-registers"], cwd=REPO, env=env)
    allowed = {int(line, 16) for line in offsets.splitlines()}
    used = captured_registers(captures)
    log = LOGS / "m3-pm4-register-map.log"
    with log.open("w") as f:
        for reg in sorted(allowed | used):
            status = "allowed" if reg in allowed else "unexpected"
            print(f"0x{reg:04x}", registers.get(reg, "UNDEFINED"), status,
                  "emitted" if reg in used else "uncovered", file=f)
    if not allowed or allowed - registers.keys() or used != allowed:
        raise SystemExit(f"Invalid or uncovered A8XX register list. See {log}")
    print(f"PASS {len(allowed)} allowed register dwords in A8XX XML and captures", log, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--replay-dir", type=Path, help="also check every captured .info under this directory")
    parser.add_argument("--mesa-xml", type=Path, help="audit the register list against pinned a6xx.xml")
    args = parser.parse_args()
    if args.mesa_xml is not None and not args.mesa_xml.resolve().is_relative_to(WORK):
        parser.error("--mesa-xml must be in the workspace")
    for d in (OUT, LOGS, BUILD/"tmp", BUILD/"modules", BUILD/"cache"):
        d.mkdir(parents=True, exist_ok=True)
    # The two policies below must be independent of a developer's ambient
    # experiments, e.g. forced GMEM, skipped barriers or a capture path.
    env = {k: v for k, v in os.environ.items() if not k.startswith(("NM_", "NATIVE_METAL_"))}
    env.update(TMPDIR=str(BUILD/"tmp")+"/", CLANG_MODULE_CACHE_PATH=str(BUILD/"modules"),
               XDG_CACHE_HOME=str(BUILD/"cache"), ASAN_OPTIONS="halt_on_error=1",
               UBSAN_OPTIONS="halt_on_error=1")
    expected = []
    if args.replay_dir is not None:
        d = args.replay_dir.resolve()
        expected = sorted(d.rglob("*.info")) if d.is_relative_to(WORK) else []
        if not expected:
            parser.error("--replay-dir must contain .info captures in the workspace")

    def run(log_name, *cmd, extra=None, reject=False):
        log = LOGS / ("m3-pm4-" + log_name + ".log")
        with log.open("w") as f:
            print("$", shlex.join(map(str, cmd)), file=f, flush=True)
            result = subprocess.run(cmd, cwd=REPO, env=env | (extra or {}),
                                    stdout=f, stderr=subprocess.STDOUT, check=False)
        output = log.read_text(errors="replace")
        if (result.returncode != int(reject) or (reject and "FAIL:" not in output) or
                "ERROR: AddressSanitizer" in output or "runtime error:" in output):
            raise SystemExit(f"Failed {log}\n{output[-4000:]}")
        print("PASS", log_name, "(expected rejection)" if reject else "", log, flush=True)

    flags = ["clang++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
             "-Wno-missing-field-initializers", "-fno-omit-frame-pointer",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             "-I", REPO/"schema/include", "-I", PM4/"include",
             "-I", PM4/"third_party/mesa-registers/generated"]
    objs = []
    for src in sorted((PM4/"src").glob("*.cpp")):
        obj = OUT/(src.stem+".o")
        run("build-"+src.stem, *flags, "-c", src, "-o", obj)
        objs.append(obj)
    tests, replay = OUT/"tests", OUT/"x2-85-replay"
    run("build-suite", *flags, PM4/"tests/pm4_a740_test.cpp", *objs, "-o", tests)
    run("build-replay", *flags, PM4/"tests/x2_85_replay.cpp", *objs, "-o", replay)
    run("default", tests)
    run("strict", tests, extra={"NATIVE_METAL_DISABLE_FAST_SYNC": "1",
                                "NATIVE_METAL_DISABLE_SDS_DEDUP": "1"})
    captures = Path(tempfile.mkdtemp(prefix="capture-", dir=OUT))
    run("x2", tests, "--x2-85", extra={"NM_X2_PM4_CAPTURE_DIR": str(captures)})
    cases = sorted(captures.glob("*.info"))
    if len(cases) < 8:
        raise SystemExit(f"Missing positive captures in {captures}")
    run("capture", replay, *cases)
    if args.mesa_xml is not None:
        audit_registers(args.mesa_xml, tests, env, captures)
    # Do not alter actual captures. Change a header parity bit, then an
    # immutable batch byte. Each should fail independently and explicitly.
    src = cases[0].with_suffix("")
    bad = captures/"negative"
    bad.mkdir()
    for path in captures.glob(src.name+".*"):
        (bad/path.name).write_bytes(path.read_bytes())
    for suffix, offset, label in ((".0.pm4", 1, "packet"), (".batch", -1, "crc")):
        target = bad/(src.name+suffix)
        original = target.read_bytes()
        changed = bytearray(original)
        changed[offset] ^= 0x80
        target.write_bytes(changed)
        run("reject-"+label, replay, bad/cases[0].name, reject=True)
        target.write_bytes(original)
    if expected:
        run("replay-dev", replay, *expected)
    print(f"Validated {len(cases)} locally emitted batches plus {len(expected)} supplied captures.")


if __name__ == "__main__":
    main()
