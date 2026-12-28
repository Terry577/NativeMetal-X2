#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Independent baseline probe. No device open, remote source or system driver required."""
import os
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
ws = here.parents[2]
out = ws/'.build'/'probe'
out.mkdir(parents=True,exist_ok=True)
os.environ.update(TMPDIR=str(out)+'/', CLANG_MODULE_CACHE_PATH=str(ws/'.build/modules'),
                  KMD_CAPTURE=str(out/'baseline.rd'))
def run(*cmd):
    subprocess.run(cmd, cwd=out, check=True)
if len(sys.argv) not in (1,4):
    sys.exit("usage: x285_host_probe.py [Surface-X2-Hackintosh NativeMetal-A840 mesa]")
surface, ref, mesa = [Path(p).resolve() for p in sys.argv[1:]] if len(sys.argv)>1 else (
    ws/'Surface-X2-Hackintosh', ws/'NativeMetal-A840', ws/'mesa')
for path, rev in [(surface,'6c5b0e19bbc185fa4058d3010d56384301fe9efc'),
                  (ref,'5620c1960cfd2d2fb6588a87cbf409ea61e52134'),
                  (mesa,'85fda3b36405bcaea8bffc64aa4f2651dc90770d')]:
    if not path.is_relative_to(ws) or subprocess.check_output(['git','rev-parse','HEAD'],cwd=path,text=True).strip()!=rev:
        sys.exit('unexpected checkout: '+str(path))
    run('git','-C',path,'diff','--exit-code','HEAD','--')
    print(path.name,rev,flush=True)
backend=(ref/'rust/backend-xnu-adreno/src/lib.rs').read_text()
if backend.count('queue: self.queue_id,') < 2 or 'queue_id: q_rep.queue,' not in backend:
    sys.exit('A840 queue handling changed')
run('clang++','-std=c++20','-I',surface/'drivers/gpu/native',here/'queue_probe.cpp',
    '-framework','IOKit','-framework','CoreFoundation','-o','queue_probe')
run('./queue_probe')
b=ws/'.build/mesa-host/src'
run('clang','-std=c11','-DHAVE_PTHREAD=1','-DHAVE_STRUCT_TIMESPEC=1','-DHAVE_TIMESPEC_GET=1',
    '-DHAVE_FUNC_ATTRIBUTE_PACKED=1','-DUTIL_ARCH_LITTLE_ENDIAN=1','-DUTIL_ARCH_BIG_ENDIAN=0',
    '-I',mesa/'include','-I',mesa/'src','-I',mesa/'src/freedreno','-I',b,
    here/'layout_probe.c',b/'freedreno/common/libfreedreno_common.a',b/'util/libmesa_util.a',
    b/'c11/impl/libmesa_util_c11.a',b/'util/blake3/libblake3.a','-lz','-lc++','-o','layout_probe')
run('./layout_probe')
