#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build the arm64 probe. Exercise only the original Surface host stand-in."""
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

CRATE = Path(__file__).resolve().parents[1]
WS = CRATE.parents[2]
SURFACE = WS / 'Surface-X2-Hackintosh'
OUT = WS / '.build'
LOG = OUT / 'logs'
CARGO = OUT / 'submission-target'
LIB = OUT / 'm2-kmd-host.dylib'
BINARY = CARGO / 'release/examples/surface_bo'
PIN = '6c5b0e19bbc185fa4058d3010d56384301fe9efc'


def require(ok, reason):
    if not ok:
        raise SystemExit(reason)


def check_capture(path):
    """Follow every client IB through the simulated SMMU capture, before writes."""
    buffers, pending, frames = {}, None, 0
    with path.open('rb') as rd:
        require(rd.read(16) == struct.pack('<IIQ', 14, 8, 0x44070031), 'incorrect RD chip')
        while header := rd.read(8):
            section, n = struct.unpack('<II', header)
            data = rd.read(n)
            require(len(data) == n, 'truncated RD section')
            if section == 3:  # RD_GPUADDR
                lo, size, hi = struct.unpack('<III', data)
                require(pending is None, 'missing buffer contents')
                pending = (lo | hi << 32, size)
            elif section == 12:  # RD_BUFFER_CONTENTS
                require(pending and pending[1] == n, 'bad buffer size')
                buffers[pending[0]] = data
                pending = None
            elif section == 6:  # RD_CMDSTREAM_ADDR
                lo, words, hi = struct.unpack('<III', data)
                ring = buffers[lo | hi << 32]
                require(len(ring) == words * 4 and words == 63 + 4 * 64, 'unexpected native frame')
                targets = [va for va, b in buffers.items() if va >= 1 << 32 and len(b) == 4096]
                require(len(targets) == 1, 'expected one application target')
                target = targets[0]
                require(buffers[target] == b'\xa5' * 1920 + bytes(256) + b'\xa5' * 1920,
                        'target was not initialized with zero middle and two sentinels')
                for i in range(64):
                    op, ib, count = struct.unpack_from('<IQI', ring, 4 * (24 + i * 4))
                    require(op == 0x70bf8003 and count == 4 and ib >= 1 << 32, 'bad IB header or address')
                    spans = [(b, ib-va) for va, b in buffers.items()
                             if va != target and va <= ib and ib + 16 <= va + len(b)]
                    require(len(spans) == 1, 'unmapped or aliased IB')
                    value = 0x5a000000 | (frames + 1) << 8 | (i + 1)
                    require(struct.unpack_from('<IQI', *spans[0]) == (0x703d8003, target + 1920 + 4*i, value),
                            f'invalid CP_MEM_WRITE frame={frames} word={i}')
                frames += 1
                buffers.clear()
            else:
                raise SystemExit(f'unsupported RD section {section}')
    require(frames == 100 and not buffers and pending is None, 'incomplete capture')
    print('RD host capture OK, 100 frames, 6400 mapped writes checked before execution')


def probe(name, app, *, legacy=False, refuse=False, ring=True, delay=400):
    env = {k: v for k, v in os.environ.items() if not k.startswith(('KMD_', 'DYLD_', 'NM_V2_', 'TU_'))}
    env.update(KMD_APP=str(app), KMD_DESKTOP='1', KMD_GPU_US=str(delay),
               DYLD_INSERT_LIBRARIES=str(LIB), KMD_CAPTURE=str(OUT / f'{name}.rd'))
    if not ring:
        env.update(NM_V2_DISABLE_PM4_RING='1', KMD_WATCH='1')
    if refuse:
        env['KMD_REFUSE'] = '1'
    log = LOG / (name + '.log')
    with log.open('w') as stream:
        with subprocess.Popen([BINARY, '--host-legacy' if legacy else '--host'], cwd=OUT, env=env,
                              stdout=stream, stderr=subprocess.STDOUT) as proc:
            try:
                code = proc.wait(timeout=60)
            except subprocess.TimeoutExpired:
                proc.kill()
                raise
    text = log.read_text()
    if refuse:
        require(code and 'IoKitError { method: 0, status: -536870187 }' in text and 'PASS' not in text,
                f'expected refusal, see {log}')
        print('PASS host refuses app before submission')
        return
    require(code == 0, f'probe exited {code}, see {log}')
    summary = next(x for x in text.splitlines() if x.startswith('KMD HOST '))
    counts = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', summary)}
    for field, value in dict(opens=1, place=app, live=0, lost=0, ownmib=0, left=1,
                             newqueue=1, closequeue=1, apprefused=0).items():
        require(counts[field] == value, f'bad {field} in {log}')
    require(counts['alloc'] == counts['free'] == counts['map'] == counts['maps'] == counts['unmaps']
            == counts['cpumap'] == counts['cpuunmap'], f'BO or mapping leak in {log}')
    if legacy:
        require('queue=1 rejected=0xe00002c2 queue=0 accepted=1' in text and
                counts['submit'] == 2 and counts['frames'] == 1, 'legacy control failed')
    else:
        require('PASS mode=host-simulation submitted=100 completed=100' in text
                and counts['frames'] == counts['submit'] == 100
                and counts['calls'] == counts['writes'] == 6400
                and counts['wait'] >= 199, f'submission mismatch in {log}')
        if ring:
            check_capture(OUT / f'{name}.rd.{proc.pid}')
        else:
            require('odd=0 | commands 6400 changed 0 gone 0' in text, 'in-flight IB changed or lost')
        if delay > 100000:
            require(counts['wait'] > 199, 'no Method 6 retry observed')
    print(name, summary)


def main():
    require(sys.platform == 'darwin', 'macOS required')
    require(SURFACE.resolve().is_relative_to(WS), 'unexpected Surface path')
    require(subprocess.check_output(['git', '-C', SURFACE, 'rev-parse', 'HEAD'], text=True).strip() == PIN,
            'Surface baseline mismatch')
    subprocess.run(['git', '-C', SURFACE, 'diff', '--exit-code', 'HEAD', '--', 'drivers/gpu'], check=True)
    for path in [LOG, OUT/'tmp', OUT/'cargo', OUT/'modules', OUT/'cache', OUT/'surface']:
        path.mkdir(parents=True, exist_ok=True)
    os.environ.update(TMPDIR=str(OUT/'tmp')+'/', CARGO_HOME=str(OUT/'cargo'),
                      CARGO_TARGET_DIR=str(CARGO), CARGO_BUILD_JOBS='2',
                      CLANG_MODULE_CACHE_PATH=str(OUT/'modules'), XDG_CACHE_HOME=str(OUT/'cache'))
    subprocess.run(['cargo', 'test', '--offline', '--locked', '-p', 'backend-xnu-adreno',
                    '--', '--test-threads=2'], cwd=CRATE, check=True)
    subprocess.run(['cargo', 'build', '--offline', '--locked', '--release',
                    '--example', 'surface_bo'], cwd=CRATE, check=True)
    subprocess.run(['clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-dynamiclib',
                    '-I', SURFACE/'drivers/gpu/native', CRATE.parents[1]/'tools/x2/host_service.cpp',
                    '-framework', 'IOKit',
                    '-framework', 'CoreFoundation', '-o', LIB], cwd=OUT, check=True)
    no_fixture = subprocess.run([BINARY, '--host'], cwd=OUT, env={}, capture_output=True, text=True)
    require(no_fixture.returncode == 1 and 'host stand-in missing' in no_fixture.stderr,
            'host stand-in guard did not reject missing fixture')
    probe('m2-host-control', 1, legacy=True)
    probe('m2-host-refused', 1, refuse=True)
    probe('m2-host', 1)
    probe('m2-host-24', 24, ring=False)
    probe('m2-host-long-wait', 2, ring=False, delay=120000)
    binary = OUT/'surface/surface_bo'
    shutil.copyfile(BINARY, binary)
    binary.chmod(0o755)
    subprocess.run(['lipo', '-verify_arch', 'arm64', binary], check=True)
    subprocess.run(['codesign', '--verify', '--strict', binary], check=True)
    print('M2 host simulation only. Surface not tested. Probe:', binary)


if __name__ == '__main__':
    main()
