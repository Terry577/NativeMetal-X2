#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Cross-check captured X2 render draws against their batches and the test scene.
Reads only files in a test_render_host.py capture directory. No GPU or replay.
"""
import argparse
import json
from collections import Counter, defaultdict
from pathlib import Path
import re
import struct
import sys
import zlib

SCENES = ('same', 'split', 'texture', 'triangle', 'hole', 'blend')
CASE = re.compile(r'(\d+)x(\d+)-(\w+)-(bgra|rgba)-(immediate|delayed)')
LIMITS = ('Scope: exported batches only (at most 16 per case, 8 frames for split). '
          'No BO contents: cannot verify shader bytes, actual descriptor entries, sampler, '
          'vertex or color data, texels, GPU visibility, execution, or pixel correctness.')


def check(test, message):
    if not test:
        raise ValueError(message)


def read(path):
    check(not path.is_symlink() and path.is_file(), f'missing or unsafe capture: {path.name}')
    return path.read_bytes()


def pair(words, i):
    return words[i] | (words[i+1] << 32)


def pm4(data):
    # freedreno_pm4.h, adreno_pm4.xml.h and a6xx.xml.h. Snapshot register
    # values at the draw, including state inherited from earlier packets.
    words = struct.unpack(f'<{len(data)//4}I', data)
    regs, draws, events, dirty = {}, [], [], False
    i = 0
    while i < len(words):
        h = words[i]
        kind = h >> 28
        check(kind in (4, 7), f'bad PM4 type at word {i}')
        count, code = ((h & 127, h >> 8 & 0x3ffff) if kind == 4
                       else (h & 0x3fff, h >> 16 & 127))
        for value, bit in ((count, 7 if kind == 4 else 15), (code, 27 if kind == 4 else 23)):
            check((value.bit_count() + (h >> bit & 1)) % 2, f'PM4 parity at word {i}')
        args = words[i+1:i+1+count]
        check(len(args) == count, 'truncated PM4')
        if kind == 4 or code == 0x5c:  # CP_CONTEXT_REG_BUNCH
            check(count and (kind == 4 or count % 2 == 0), 'invalid register packet')
            writes = enumerate(args, code) if kind == 4 else zip(args[::2], args[1::2])
            for r, v in writes:
                regs[r] = v
                if 0xab0a <= r <= 0xab0d:
                    dirty = True
                if r == 0xab1f:  # SP_UPDATE_CNTL after bindless base writes
                    dirty = False
        elif code == 0x46:  # CP_EVENT_WRITE7
            events.append(args[0])
        elif code == 0x26:  # CP_WAIT_FOR_IDLE
            events.append('idle')
        elif code == 0x38:  # CP_DRAW_INDX_OFFSET, triangle, 1 instance, 3 vertices
            check(args == (0x184, 1, 3) and not dirty, 'draw parameters or missing SP_UPDATE_CNTL')
            draws.append((regs.copy(), events))
            events = []
        else:
            check(code in (0x12, 0x13, 0x17, 0x1d, 0x23, 0x43, 0x63, 0x64, 0x65),
                  f'unhandled PM4 opcode {code:#x} at word {i}')
        i += 1 + count
    check(ordered(events, 0x21, 0x31, 'idle'), 'missing final color/cache clean and idle')
    return draws


def ordered(events, *expected):
    remaining = iter(events)
    return all(x in remaining for x in expected)


def batch(data):
    # schema/include/native_metal/command_batch.h, resource_contract.h
    h = struct.unpack_from('<28I', data)
    check(h[:4] == (0x4e4d4342, 0x20001, len(data), 112), 'batch ABI')
    check(zlib.crc32(data[:104]+bytes(4)+data[108:]) == h[26], 'batch checksum')
    check(h[17] == 64*h[12] and h[19] == 80*h[13] and h[21] == 32*h[14]
          and h[24]+h[25] == len(data), 'batch sizes')
    resources, refs = [], defaultdict(list)
    for i in range(h[13]):
        r = struct.unpack_from('<20I', data, h[18]+80*i)
        check(pair(r, 6) == pair(h, 8) and pair(r, 4) >= 1 << 32 and pair(r, 8),
              'resource generation or truncated application address')
        resources.append(r)
    for i in range(h[14]):
        cmd, rid, offset, va, access, _ = struct.unpack_from('<IIQQII', data, h[20]+32*i)
        r = resources[rid]
        check(cmd < h[12] and va == pair(r, 4)+offset and offset < pair(r, 8), 'relocation')
        refs[cmd].append((r[3], va, access, pair(r, 8)-offset, r))
    for i in range(h[12]):
        op, _, _, _, _, off, size, *args = struct.unpack_from('<HH5I5Q', data, h[16]+64*i)
        check(off+size <= h[25], 'payload bounds')
        yield op, args, struct.unpack_from(f'<{size//4}I', data, h[24]+off), refs[i]


def expected_ops(scene, first):
    one = [1, 42, 48, 48, 40]
    extra = [43 if first else 42] if first or scene == 'blend' else []
    if first or scene in ('blend', 'triangle'):
        extra += [48, 48, 40]
    return one + extra + [2] + ([30]+one+[2] if scene == 'same' else [])


def draw_state(regs, pipeline, lengths, bindings, image, sample, blend, width, slot):
    target, w, h, pitch, array_pitch, fmt = image
    check((pair(regs, 0xa81c), pair(regs, 0xa983)) == pipeline
          and (regs[0xa824], regs[0xab05]) == lengths, 'SP shader base or length')
    check(all(pair(regs, 0xab0a+2*j) == (bindings[j] | 3) for j in (0, 1)), 'SP descriptor base')
    if sample:
        check(regs[0xab04] & 3 == 3 and regs[0x881f] & 1 and regs[0xa980] & 0x400000,
              'missing FS bindless texture/sampler, PIXLODENABLE or varying input')
    check(not regs[0x8234] & 1 and regs[0x8240] == 0 and regs[0x8241] == ((h-1)<<16 | (width-1))
          and regs[0x8270] == 0 and regs[0x8271] == ((h-1)<<16 | (w-1)), 'PM4 scissor')
    viewport = struct.unpack('<6I', struct.pack('<6f', w/2, w/2, h/2, -h/2, 0, 1))
    check(tuple(regs[0x82d0+i] for i in range(6)) == viewport, 'viewport scale or offset')
    mrt = 0x8820 + 8*slot
    check(pair(regs, mrt+5) == target and regs[mrt+3]*64 == pitch and regs[mrt+4]*64 == array_pitch
          and regs[mrt+2] == (0x2030 if fmt == 'bgra' else 0x30), 'MRT base/stride/format')
    check(regs[mrt] & 0x780 == 0x780 and regs[0xa996+slot] != 0xff
          and (not slot or (not pair(regs, 0x8825) and regs[0xa996] == 0xff)), 'MRT hole')
    # Source alpha / one minus source alpha for RGB, one / one minus source alpha for alpha.
    check(regs[0x8865] & 1 == blend and regs[mrt] & 3 == 3*blend
          and (not blend or regs[0x8821] == 0x07010706), 'blend state')


def audit(path, match, totals):
    w, h, scene, fmt, timing = match.groups()
    w, h = int(w), int(h)
    check(32 <= w <= 2880 and 32 <= h <= 1920 and scene in SCENES and not path.is_symlink(), 'unknown case or symlink')
    if (path/'pm4').is_dir():
        log = read(path/'native.log').decode()
        path = path/'pm4'
        check(not path.is_symlink(), 'unexpected capture symlink')
    else:
        log = read(path/'render.log').decode()
    line = re.search(rf'scene={scene} size={w}x{h} format={fmt} frames=(\d+) read={timing}', log)
    check(line, 'missing frame count or scene identity in render.log')
    split = scene == 'split'
    n = min(16, int(line[1]) * (2 if split else 1))
    files = list(path.glob('*.info'))
    check(n >= 2*(1+split) and len(files) == n, f'insufficient capture for frame changes, expected {n} batches')
    base = files[0].stem.rsplit('-', 1)[0]
    check(re.fullmatch(r'x2-85-\d+', base), 'capture prefix')
    targets, fragment, old_desc = {}, {}, set()
    slot = int(scene == 'hole')
    format_id = 80 if fmt == 'bgra' else 70
    last_attachment = None
    for idx in range(n):
        prefix = path / f'{base}-{idx}'
        try:
            info = read(prefix.with_suffix('.info')).split()
            check(info[:3] == [b'NMX2', b'1', b'44070031'] and len(info) == 9 and info[-1] == b'1',
                  'requires one X2 IB per capture')
            draws = pm4(read(prefix.with_suffix('.0.pm4')))
            frame = idx//2 if split else idx
            cut = 1 + (13*frame + w//3) % (w-2)
            dual = scene in ('same', 'split')
            first = dual and (not split or idx % 2 == 0)
            desc = set()
            pipeline, target, source = None, None, None
            bindings = {}
            draw = 0
            commands = list(batch(read(prefix.with_suffix('.batch'))))
            check([c[0] for c in commands] == expected_ops(scene, first), 'unexpected pass or draw sequence')
            for op, args, p, refs in commands:
                if op == 1:  # SYSMEM, attachment slot 0 or hole at slot 0
                    check(p[:6] == (slot+1, 0, w, h, 1, 0), 'pass layout')
                    a = p[8+slot*16:24+slot*16]
                    target = pair(a, 0)
                    check(len(refs) == 1 and refs[0][:3] == (2, target, 3)
                          and refs[0][3] >= pair(a, 2) >= a[6]*h and a[6] >= w*4
                          and a[4:6] == (w, h) and a[8:10] == (format_id, 1 << 16), 'color attachment')
                    attachment = refs[0][4]
                    check(attachment[16:] == (format_id << 16, w, h, a[6])
                          and target == pair(attachment, 4), 'attachment metadata')
                    image = (target, w, h, a[6], a[7], fmt)
                    width = w
                    source, pipeline = None, None
                elif op == 30:
                    check(args[:3] == [32, 6, 1], 'unexpected render-to-sample barrier')
                elif op == 42:  # VS and FS shader relocations
                    pipeline = (pair(p, 0), pair(p, 8))
                    lengths = (p[3], p[11])
                    check(tuple(args[:2]) == pipeline and len(refs) == 2, 'shader VA')
                    for ref, va, length in zip(refs, pipeline, lengths):
                        check(ref[:3] == (9, va, 4) and va%128 == 0 and 0 < length*128 <= ref[3],
                              'shader extent or relocation')
                elif op == 43:
                    check(first and p[6:10] == (0, 0, cut, h), 'stale batch scissor')
                    width = cut
                elif op == 48:  # graphics bindless, slot 0 = VS, 1 = FS
                    stage, va = args[:2]
                    check(stage in (0, 1) and va%64 == 0 and va not in desc and len(refs) == 2
                          and refs[0][:3] == (7, va, 1) and refs[0][3] >= 64, 'descriptor relocation')
                    bindings[stage] = va
                    desc.add(va)
                    if stage == 1 and refs[1][0] == 2:
                        source = refs[1][1]
                        sampled = r = refs[1][4]
                        size = (2, 2) if scene == 'texture' else (w, h)
                        check(source == pair(r, 4) and refs[1][2] == 1 and r[17:19] == size
                              and r[16] == format_id << 16 and pair(r, 8) >= r[19]*size[1]
                              and r[19] >= 4*size[0]
                              and (source + pair(r, 8) <= target or target + pair(attachment, 8) <= source), 'bad sampled image')
                    else:
                        check(refs[1][0] == 1 and refs[1][2] == 1, 'missing constant buffer')
                elif op == 40:
                    regs, events = draws[draw]
                    sample = scene == 'texture' or (dual and (not first or draw == 2))
                    blend = scene == 'blend' and draw == 1
                    check((source is not None) == sample, 'missing or unexpected texture reference')
                    if sample and dual:
                        check(sampled == last_attachment, 'second pass does not reference first target')
                        if not split:
                            check(ordered(events, 0x21, 0x31, 'idle', 0x33, 'idle'), 'pass cache barrier')
                    if not draw:
                        check(ordered(events, 0x33, 'idle'), 'IB cache invalidate')
                    key = (frame%2 if timing == 'delayed' else 0, sample)
                    check(targets.setdefault(key, (target, source)) == (target, source), 'unstable image pairing')
                    if key[0]:
                        check(target != targets[(0, sample)][0] and (not sample or source != targets[(0, sample)][1]),
                              'delayed image reuse')
                    draw_state(regs, pipeline, lengths, bindings, image, sample, blend, width, slot)
                    bindings.clear()
                    variant = 'swap' if sample and dual and frame%2 else 'sample' if sample else 'base'
                    if not blend:
                        check(fragment.setdefault(variant, pipeline[1]) == pipeline[1], 'unstable FS variant')
                    totals['scissor_changes'] += first and draw == 1
                    totals['draws'] += 1
                    totals['samplings'] += sample
                    last_attachment = attachment
                    draw += 1
            check(draw == len(draws), 'unexpected PM4 draw count')
            check(not desc.intersection(old_desc), 'descriptor addresses reused across adjacent captures')
            old_desc = desc
            totals['batches'] += 1
            totals['descriptors'] += len(desc)
            totals['frames'] += not split or idx%2 == 1
        except (ValueError, IndexError, KeyError, struct.error, OSError) as err:
            raise ValueError(f'{prefix.name}: {err}') from err
    if scene in ('same', 'split'):
        check(len(set(fragment.values())) == 3, 'no alternating sample/swap shaders')
    totals[scene] += 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture_root', type=Path)
    root = parser.parse_args().capture_root
    check(root.resolve().is_relative_to(Path(__file__).resolve().parents[3]),'keep captures in the workspace')
    print(LIMITS, flush=True)
    totals, cases = Counter(), set()
    for path in sorted(root.iterdir()):
        if match := CASE.fullmatch(path.name):
            try:
                audit(path, match, totals)
                cases.add(path.name)
            except ValueError as err:
                raise ValueError(f'{path.name}: {err}') from err
    if (root/'report.json').is_file():
        report = json.loads(read(root/'report.json'))
        check(cases == {item['case'] for item in report['results']}, 'missing or unexpected case directories')
        check(totals['batches'] == report['summary']['replayed'], 'capture count differs from replay count')
    missing = [s for s in SCENES if not totals[s]]
    check(not missing, f'missing scenes, cannot audit {missing}')
    print('PASS exported draw state', *(f'{k}={v}' for k, v in totals.items()))


if __name__ == '__main__':
    try:
        main()
    except (ValueError, KeyError, TypeError, OSError) as err:
        sys.exit(f'FAIL {err}')
