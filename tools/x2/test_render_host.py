#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate native compilation, emission and submissions against the unmodified host service. No rasterizer."""
import argparse
import itertools
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT.parent/'.build'
KIT = OUT/'surface'
SCENES = ('triangle','texture','blend','hole','same','split')


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def numbers(line):
    return {k:int(v) for k,v in re.findall(r'(\w+)=(\d+)',line)}


def run(exe, *args, dest, env, expected_failure=False):
    with dest.open('wb') as log:
        result = subprocess.run([KIT/exe,*map(str,args)], cwd=dest.parent, env=env,
                                stdout=subprocess.PIPE, stderr=log, timeout=120)
        if exe=='x2-render':
            check(not result.stdout, f'host produced a pixel stream, see {dest}')
        else:
            log.write(result.stdout)
    check(result.returncode==1 if expected_failure else result.returncode==0,
          f'unexpected exit {result.returncode}, see {dest}')
    return dest.read_text()


def case(base, env, width, height, frames, scene, fmt, read):
    name = f'{width}x{height}-{scene}-{fmt}-{read}'
    path = base/name
    path.mkdir()
    print(name, flush=True)
    settings = dict(env, NM_X2_PM4_CAPTURE_DIR=str(path))
    text = run('x2-render','--host',width,height,frames,scene,fmt,read,
               dest=path/'render.log',env=settings)
    check('pixels=NOT_TESTED' in text and 'backend=host-service' in text and
          'kernel=0x44070031 mesa=0xffff44070031' in text and
          text.count('native_images=1 turnip_images=0 software_icd_images=0 translation_images=0')==2,
          f'bad identity or dependencies in {path}')
    stages = re.findall(r'AIR stage=(\d+) target=0x44070031 IR3=[1-9]\d* bytes cache=(hit|miss)', text)
    check({s for s,_ in stages}=={'0','1'} and len(stages)==text.count('AIR stage='), 'missing real shaders')
    submits = frames*(2 if scene=='split' else 1)
    passes = frames*(2 if scene in ('same','split') else 1)
    counters = numbers(next(line for line in text.splitlines() if line.startswith('submits=')))
    check(f'submits={submits} completed={submits} sysmem={passes} gmem=0 ubwc=0 unsupported=0 '
          'cpu_blit_attempts=0 inflight=0 ' in text, f'unexpected pipeline counters in {path}')
    kmd = numbers(text.split('KMD HOST ')[-1].splitlines()[0])
    for k,v in dict(opens=1,refused=0,frames=submits,submit=submits,calls=submits,lost=0,live=0,
                    ownmib=0,left=1,apprefused=0,newqueue=1,closequeue=1,writes=0,place=int(env['KMD_APP'])).items():
        check(kmd[k]==v, f'bad {k} in {path}')
    check(0<kmd['alloc']==kmd['free']==kmd['map']==kmd['maps']==kmd['unmaps']==kmd['cpumap']
          ==kmd['cpuunmap'] and kmd['wait']>=submits, f'leak or missing wait in {path}')
    watched = text.split('KMD WATCHED ')[-1].splitlines()[0]
    check(watched.startswith(f'odd=0 | commands {submits} changed 0 gone 0') and
          not re.search(r'(?:changed|gone) [1-9]',watched), f'in-flight data changed in {path}')
    samples = sorted(path.glob('*.info'))
    check(len(samples)==min(16,submits),f'incomplete PM4 capture in {path}')
    replay = run('x2-85-replay',*samples,dest=path/'replay.log',env=env)
    check(replay.count('identical re-emission')==len(samples),'incomplete re-emission')
    return dict(case=name,frames=frames,submits=submits,completed=counters['completed'],
                sysmem=counters['sysmem'],replayed=len(samples),wait_calls=kmd['wait'],bo=kmd['alloc'],
                max_inflight=kmd['flying'],peak_kib=kmd['peak'],rss=numbers(text)['process_peak_rss'],
                peak_resident=counters['sampled_peak_resident'],hits=text.count('cache=hit'),
                misses=text.count('cache=miss'))


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--smoke',action='store_true',help='4 frames per case, 64x64 only')
    args=ap.parse_args()
    check(sys.platform=='darwin','requires an arm64 macOS host')
    runs=OUT/'m3-runs'
    runs.mkdir(parents=True,exist_ok=True)
    base=Path(tempfile.mkdtemp(dir=runs))
    print('Host artifacts:',base,flush=True)
    fixture=ROOT.parent/'Surface-X2-Hackintosh'
    check(subprocess.check_output(['git','rev-parse','HEAD'],cwd=fixture,text=True).strip()==
          '6c5b0e19bbc185fa4058d3010d56384301fe9efc','unrecognized host fixture')
    subprocess.run(['git','diff','--exit-code','HEAD','--','drivers/gpu'],cwd=fixture,check=True)
    clean={k:v for k,v in os.environ.items() if not k.startswith(
        ('KMD_','DYLD_','NM_','NATIVE_METAL_','TU_','VK_','SURFACE_','XNU_CPU_'))}
    clean.update(TMPDIR=str(base)+'/',CLANG_MODULE_CACHE_PATH=str(OUT/'modules'),
                 NATIVE_METAL_CACHE_DIR=str(base/'cache'))
    lib=base/'x2-service.dylib'
    subprocess.run(['clang++','-std=c++17','-O1','-Wall','-Wextra','-Werror','-dynamiclib',
                    '-I',fixture/'drivers/gpu/native',ROOT/'tools/x2/host_service.cpp',
                    '-framework','IOKit','-framework','CoreFoundation','-o',lib],env=clean,cwd=base,check=True)
    run('x2-inspect','--host',dest=base/'no-fixture.log',env=clean,expected_failure=True)
    env=dict(clean,KMD_APP='1',KMD_DESKTOP='1',KMD_GPU_US='1200',KMD_WATCH='1',
             KMD_CAPTURE=str(base/'unused.rd'),DYLD_INSERT_LIBRARIES=str(lib))
    probe=run('x2-inspect','--host',dest=base/'device.log',env=env)
    check('frames=0 calls=0' in probe and 'device + Mesa target checked' in probe, 'device probe failed')
    frames=4 if args.smoke else 100
    rows=[]
    for (w,h),scene,fmt,read in itertools.product([(64,64)] if args.smoke else [(64,64),(2880,1920)],
                                                  SCENES,('bgra','rgba'),('immediate','delayed')):
        rows.append(case(base,env,w,h,frames,scene,fmt,read))
    check(rows[0]['misses']>=2 and rows[1]['hits']>=2 and not rows[1]['misses'],'cold/warm mismatch')
    check(any(row['max_inflight']==2 for row in rows if 'delayed' in row['case']),'no overlap observed')
    for key in ('SKIP_COMPUTE','SKIP_SHADERS','SKIP_BATCH_ID','SKIP_HUGE_WORDS','PROFILE_PASSES'):
        result=run('x2-render','--host',64,64,1,'same','bgra','immediate',dest=base/(key+'.log'),
                   env={**env,'NATIVE_METAL_'+key:'1'},expected_failure=True)
        check('frames=0 calls=0' in result and 'FAIL' in result, 'unexpected submission with '+key)
    high=base/'slot24'
    high.mkdir()
    case(high,dict(env,KMD_APP='24'),64,64,8,'same','bgra','delayed')
    high_log=(high/'64x64-same-bgra-delayed/render.log').read_text()
    check('va_start=0xc80000000' in high_log, 'lost high application slot bits')
    # Separate clients: neither fault may retry or reach the second frame.
    fault=base/'closed.flag'
    denied=run('x2-render','--host',64,64,3,'triangle','bgra','immediate',
               dest=base/'submit-fault.log',env=dict(env,KMD_FAIL='submit=15',KMD_FLAG=str(fault)),
               expected_failure=True)
    check(fault.is_file() and 'frames=0 calls=0' in denied and ' submit=1 ' in denied and
          'nm_v2_batch_commit failed' in denied, 'submit fault lost or retried')
    timeout=run('x2-render','--host',64,64,3,'triangle','bgra','immediate',
                dest=base/'wait-timeout.log',env=dict(env,KMD_GPU_US='5500000'),expected_failure=True)
    check('frames=1 calls=1' in timeout and ' submit=1 ' in timeout and
          'wrc=-10 fence=1' in timeout, 'fence timeout not propagated or submission retried')
    sums={key:sum(row[key] for row in rows) for key in
          ('frames','submits','completed','sysmem','replayed','wait_calls','bo','hits','misses')}
    sums.update({key:max(row[key] for row in rows) for key in
                 ('max_inflight','peak_kib','rss','peak_resident')})
    summary=dict(mode='host simulation',gpu_pixels='NOT TESTED',cases=len(rows),**sums)
    (base/'report.json').write_text(json.dumps(dict(summary=summary,results=rows),indent=2)+'\n')
    subprocess.run([sys.executable,ROOT/'tools/x2/audit_frames.py',base],check=True)
    print(json.dumps(summary,sort_keys=True))


if __name__=='__main__':
    main()
