#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Trace the host-only Surface RD ring to uploaded X2 shaders, descriptors and BOs.

Use --capture-host once to create a fresh capture with x2-render --host.
Pass its directory for subsequent read-only checks. No GPU or rasterizer.
"""
import argparse
from collections import Counter
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from audit_frames import SCENES, audit, batch, CASE, check, pair, pm4, read

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT.parent / '.build'
HOST_SHA = 'aa59a0f0b68805bb3106f5eb585ebe11a3ff07bc7566cb5038057d13353e24be'
OLD = b'if (r.second<=(2u<<20)) dump(r.first,r.second);'
NEW = OLD.replace(b'2u', b'4u')
CONTROL = 'texture'
MIB = 1 << 20


def source_pair(source):
    # Only the diagnostic RD copy filter changes. Never edit the reference
    # checkout or install this variant into the kit or ordinary host runs.
    check(hashlib.sha256(source).hexdigest() == HOST_SHA, 'kmd_host.cpp SHA256 mismatch')
    check(source.count(OLD) == 1 and NEW not in source, 'expected one 2 MiB capture filter')
    return source.replace(OLD, NEW)


def capture():
    import resource
    check(sys.platform == 'darwin', 'capture requires macOS and the existing host kit')
    native = ROOT.parent/'Surface-X2-Hackintosh/drivers/gpu/native'
    src = read(native/'kmd_host.cpp')
    variant = source_pair(src)
    parent = WORK/'bo-audit'
    parent.mkdir(parents=True, exist_ok=True)
    check(parent.resolve() == parent, 'unexpected output directory')
    used = sum(p.stat().st_size for p in parent.rglob('*.rd.*'))
    # 8 MiB for the control, 5 * 16 MiB for the ordinary two-submission
    # scenes, 32 MiB for the split scene with four submissions.
    check(used + 120*MIB <= 240*MIB, 'capture budget reached, use --verify on an existing run')
    out = Path(tempfile.mkdtemp(dir=parent))
    print('Capture:', out, flush=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith(
        ('DYLD_', 'KMD_', 'NM_', 'NATIVE_METAL_', 'SURFACE_', 'XNU_CPU_', 'TU_', 'VK_'))}
    env.update(TMPDIR=str(out)+'/', CLANG_MODULE_CACHE_PATH=str(out/'modules'),
               XDG_CACHE_HOME=str(out/'cache'), NATIVE_METAL_DISABLE_DISK_CACHE='1')

    def limit_capture():
        # Each of the seven processes writes exactly one RD file.
        limit = (8 if original else 32 if scene == 'split' else 16)*MIB
        resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

    for original in (True, False):
        profile = out / ('original-2MiB' if original else 'capture-only-4MiB')
        profile.mkdir()
        service = profile/'host.dylib'
        if not original:
            (profile/'kmd_host.cpp').write_bytes(variant)
        subprocess.run(['clang++', '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-dynamiclib',
                        '-I', profile, '-I', native, ROOT/'tools/x2/host_service.cpp',
                        '-framework', 'IOKit', '-framework', 'CoreFoundation', '-o', service],
                       cwd=out, env=env, check=True)
        for scene in ((CONTROL,) if original else SCENES):
            folder = profile/f'64x64-{scene}-bgra-delayed'
            folder.mkdir()
            settings = dict(env, KMD_APP='1', KMD_DESKTOP='1', KMD_GPU_US='1200',
                            DYLD_INSERT_LIBRARIES=str(service), KMD_CAPTURE=str(folder/'host.rd'),
                            NM_X2_PM4_CAPTURE_DIR=str(folder))
            with (folder/'render.log').open('wb') as log:
                result = subprocess.run([WORK/'surface/x2-render', '--host', '64', '64', '2',
                                         scene, 'bgra', 'delayed'], cwd=folder, env=settings, timeout=60,
                                        stdout=subprocess.PIPE, stderr=log, preexec_fn=limit_capture)
            check(result.returncode == 0 and not result.stdout, f'host failure in {folder}')
    return out


def rd(path):
    """Yield one pre-execution VA map and its actual application IB per submission."""
    check(not path.is_symlink() and path.stat().st_size <= 32*MIB, 'unsafe or oversized RD')
    with path.open('rb') as f:
        check(f.read(16) == struct.pack('<IIQ', 14, 8, 0x44070031), 'RD chip')
        memory = {}
        while header := f.read(8):
            kind, size = struct.unpack('<II', header)
            check(size == 12 and kind in (3, 6), 'RD address section')
            lo, count, hi = struct.unpack('<III', f.read(12))
            address = lo | hi << 32
            if kind == 3:  # RD_GPUADDR followed by RD_BUFFER_CONTENTS
                check(0 < count <= 4*MIB and struct.unpack('<II', f.read(8)) == (12, count),
                      'bad RD buffer size')
                check(all(va+len(data) <= address or address+count <= va for va, data in memory.items()),
                      'overlapping RD mappings')
                memory[address] = f.read(count)
                check(len(memory[address]) == count, 'truncated RD')
            else:  # RD_CMDSTREAM_ADDR, GpuNative.h::nativeFrame with one client call
                ring = memory[address]
                check(len(ring) == 4*count and count == 67, 'unexpected native ring frame')
                op, ib, words = struct.unpack_from('<IQI', ring, 4*24)
                check(op == 0x70bf8003 and ib >= 1 << 32, 'missing application IB')
                yield memory, fetch(memory, ib, 4*words)
                memory = {}
        check(not memory, 'incomplete RD frame')


def fetch(memory, va, n):
    for start, data in memory.items():
        if start <= va and va+n <= start+len(data):
            return data[va-start:va-start+n]
    raise ValueError(f'missing BO bytes {va:#x}+{n}')


def shader(code, role, hashes):
    # Narrow checks against Mesa freedreno/isa/ir3-cat{0,5,6}.xml. These
    # distinguish the uploaded programs, not the semantics of every instruction.
    inst = [v for v, in struct.iter_unpack('<Q', code) if v]
    check(len(inst) > 1 and inst[-1] & ~(1 << 60) == 6 << 55, 'IR3 end missing')
    digest = hashlib.sha256(code).hexdigest()
    check(hashes.setdefault(role, digest) == digest, f'inconsistent {role} shader')
    if role in ('sample', 'swap'):
        # Gen8 bindless SAM mode 7: texture slot in SRC3, sampler/base in a1.x.
        a1 = None
        samples = 0
        for ins in inst:
            if ins >> 32 == 0x204880f5:  # mov immediate to a1.x
                a1 = ins & 0xffffffff
            if ins >> 61 == 5 and ins >> 54 & 31 == 3:
                tex_set = (ins >> 19 & 3)*2 + (ins >> 47 & 1)
                check(ins >> 51 & 1 and ins >> 29 & 7 == 7 and tex_set == 1
                      and ins >> 21 & 255 == 32 and a1 == (160 << 3 | 1),
                      'IR3 SAM descriptor slots or sets')
                samples += 1
        check(samples, 'no IR3 SAM')
    else:
        # ldc.k from slot 0 of the VS (0) or FS (1) set.
        vs = role == 'vertex'
        loads = [ins for ins in inst if ins >> 61 == 6 and ins >> 14 & 63 == 30
                 and ins >> 52 & 127 == 3 and ins >> 40 & 511 == 0
                 and ins >> 8 & 1 and ins >> 23 & 511 == 1]
        check(len(loads) == 1 and loads[0] >> 1 & 7 == int(not vs)
              and loads[0] >> 32 & 255 == int(vs), 'IR3 ldc.k base or vector count')


def ubo(memory, table, ref, expected, control):
    lo, hi = struct.unpack('<II', fetch(memory, table, 8))
    va = lo | (hi & 0x1ffff) << 32
    count = 16*(hi >> 17)
    check(ref[0] == 1 and ref[1] <= va and va+count <= ref[1]+ref[3] and va%16 == 0
          and count == ((len(expected)+3)//4)*16, 'UBO outside declared resource')
    if control:
        check(ref[3] == 4*MIB and ref[1] not in memory, 'unexpected control data arena')
        return
    check(fetch(memory, va, 4*len(expected)) == struct.pack(f'<{len(expected)}f', *expected),
          f'wrong UBO contents at {va:#x}: expected {expected}')


def texture(memory, table, ref, grid):
    # Gen8 MEMOBJ and sampler at FS slots 32 and 160, respectively.
    t = struct.unpack('<16I', fetch(memory, table+32*64, 64))
    sampler = struct.unpack('<16I', fetch(memory, table+160*64, 64))
    addr = t[0] | (t[1] & 0x1ffff) << 32
    w, h, stride = ref[4][17:20]
    check(addr == ref[1] and addr%64 == 0 and t[1] >> 17 == 9 and t[2] == w | h << 15
          and t[3] == (48 | 1 << 8 | 3 << 10 | 4 << 13 | 5 << 16 | 6 << 19)
          and not t[4] and t[6] == stride*8, 'wrong texture address, BGRA mapping or stride')
    check(sampler[0] == (2 | 1 << 6 | 1 << 9 | 1 << 12) and not sampler[1] and sampler[2] == 1,
          'wrong point clamp sampler')
    image = fetch(memory, addr, stride*h)
    if grid:
        check(image[:8]+image[stride:stride+8] == grid, 'stale 2x2 uploaded texture')


def verify_draws(memory, ib, commands, scene, frame, control, hashes, counts):
    def single(x):
        return struct.unpack('<f', struct.pack('<f', x))[0]

    rgb = [(31+17*frame)%256, (67+29*frame)%256, (113+43*frame)%256]
    color = [single(x/255) for x in rgb]
    x = bytes(rgb[::-1]+[255])
    y = bytes([255-v for v in rgb[::-1]]+[255])
    bindings = [refs[1] for op, _, _, refs in commands if op == 48]
    for index, (regs, _) in enumerate(pm4(ib)):
        vs, fs = bindings[index*2:index*2+2]
        vertex = fetch(memory, pair(regs, 0xa81c), regs[0xa824]*128)
        pixel = fetch(memory, pair(regs, 0xa983), regs[0xab05]*128)
        role = 'hole' if scene == 'hole' else 'color'
        if fs[0] == 2:
            role = 'swap' if frame and scene != 'texture' else 'sample'
        shader(vertex, 'vertex', hashes)
        shader(pixel, role, hashes)
        vs_table = pair(regs, 0xab0a) & ~3
        fs_table = pair(regs, 0xab0c) & ~3
        span = 2*(32.25+frame)/64 - 1 if scene == 'triangle' and index else 3
        ubo(memory, vs_table, vs, [-1, 1, span, 1, -1, -span], control)
        counts['vertex_missing' if control else 'vertex'] += 1
        if fs[0] == 2:
            texture(memory, fs_table, fs, x+y+y+x if scene == 'texture' else None)
            counts['samplers'] += 1
            counts['uploaded_grids'] += scene == 'texture'
        else:
            rgba = color+[1]
            if index:
                rgba = [0, 1, 0, .5] if scene == 'blend' else [1-c for c in color]+[1]
            ubo(memory, fs_table, fs, rgba, control)
            counts['colors'] += 1
        counts['draws'] += 1


def verify_case(base, scene, control, hashes, counts):
    folder = base/f'64x64-{scene}-bgra-delayed'
    audit(folder, CASE.fullmatch(folder.name), Counter())
    log = read(folder/'render.log').decode()
    n = 4 if scene == 'split' else 2
    check('backend=host-service' in log and 'frames=2 read=delayed' in log
          and 'pixels=NOT_TESTED' in log and 'KMD WATCHED' not in log and
          f'submits={n} completed={n}' in log and 'live=0 lost=0' in log, 'host identity or counters')
    files = list(folder.glob('host.rd.*'))
    check(len(files) == 1 and files[0].suffix[1:].isdigit(), 'expected a single host RD')
    prefix = 'x2-85-' + files[0].suffix[1:]
    regions = []
    for idx, (memory, ib) in enumerate(rd(files[0])):
        path = folder/f'{prefix}-{idx}'
        check(ib == read(path.with_suffix('.0.pm4')), 'submitted IB differs from exported PM4')
        commands = list(batch(read(path.with_suffix('.batch'))))
        verify_draws(memory, ib, commands, scene, idx//2 if scene == 'split' else idx,
                     control, hashes, counts)
        regions.append({addr: hashlib.sha256(buf).digest() for addr, buf in memory.items()
                        if len(buf) <= 2*MIB})
    check(len(regions) == n, 'incomplete RD')
    counts['submissions'] += n
    return regions


def verify(out):
    check(out.resolve().is_relative_to(ROOT.parent), 'keep captures in the workspace')
    control, variant = out/'original-2MiB', out/'capture-only-4MiB'
    check(not control.is_symlink() and not variant.is_symlink(), 'unexpected output symlink')
    source = read(variant/'kmd_host.cpp')
    check(source == source_pair(source.replace(NEW, OLD)), 'unverified host variant')
    print(f'Original kmd_host.cpp SHA256={HOST_SHA}')
    hashes, counts = {}, Counter()
    baseline = verify_case(control, CONTROL, True, hashes, counts)
    print('Original 2 MiB control, texture only. 4 MiB vertex arena omitted.', dict(counts))
    counts = Counter()
    print('Diagnostic host variant, RD capture filter raised to 4 MiB only.')
    for scene in SCENES:
        try:
            regions = verify_case(variant, scene, False, hashes, counts)
            if scene == CONTROL:
                check(regions == baseline, 'original and variant common RD regions differ')
        except (ValueError, IndexError, KeyError, OSError, struct.error) as err:
            raise ValueError(f'{scene}: {err}') from err
    check(len(set(hashes.values())) == 5, 'expected five distinct shader programs')
    print('Original vs variant texture: all common RD regions equal over both frames')
    print('IR3 SHA256 prefixes', {k: v[:16] for k, v in hashes.items()})
    print('PASS host capture, BGRA 64x64, two delayed frames per scene', dict(counts))
    print('Only uploaded BOs at submit time. GPU execution, cache visibility and raster pixels untested.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--capture-host', action='store_true')
    mode.add_argument('--verify', type=Path, metavar='DIR')
    args = parser.parse_args()
    try:
        verify(capture() if args.capture_host else args.verify)
    except (OSError, ValueError, IndexError, KeyError, struct.error, subprocess.SubprocessError) as error:
        sys.exit(f'FAIL {error}')
