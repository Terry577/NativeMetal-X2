#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host regression suite. Only --platform-host needs the extra application ABI fixture."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

N=Path(__file__).resolve().parents[2]
O=N.parent/'.build'
TOOLS=N/'tools/x2'


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--platform-host', action='store_true', help='run application ABI simulation, no live GPU')
    ap.add_argument('--loopback',action='store_true',help='include 3 tests using temporary 127.0.0.1 ports')
    bo=ap.add_mutually_exclusive_group()
    bo.add_argument('--bo-capture',action='store_true',help='additional 64x64 BO diagnostic capture, up to 120 MiB')
    bo.add_argument('--verify-bo',type=Path,help='inspect an existing BO diagnostic capture instead')
    args=ap.parse_args()
    if (args.bo_capture or args.verify_bo) and not args.platform_host:
        ap.error('BO diagnostics require --platform-host')
    python=O/'py/bin/python3'
    if sys.platform!='darwin' or not python.is_file():
        ap.error('Run python3.14 tools/x2/prepare.py on an arm64 macOS host first')
    for d in ('logs','tmp','modules','cache','cargo'):
        (O/d).mkdir(exist_ok=True)
    out=Path(tempfile.mkdtemp(prefix='checks-',dir=O/'logs'))
    print('Results:',out,flush=True)
    env={k:v for k,v in os.environ.items() if not k.startswith(
        ('NM_','NATIVE_METAL_','KMD_','TU_','VK_','DYLD_','SURFACE_','XNU_CPU_'))}
    env.update(TMPDIR=str(O/'tmp')+'/',CARGO_HOME=str(O/'cargo'),CARGO_BUILD_JOBS='2',
               CARGO_TARGET_DIR=str(O/'target'),CARGO_NET_OFFLINE='true',CLANG_MODULE_CACHE_PATH=str(O/'modules'),
               XDG_CACHE_HOME=str(O/'cache'),PYTHONDONTWRITEBYTECODE='1',RUSTUP_NO_UPDATE_CHECK='1',
               PATH=str(python.parent)+':'+env['PATH'])

    def run(name,*cmd):
        log=out/(name+'.log')
        print('Running',name,flush=True)
        with log.open('wb') as dest:
            child=dict(env,NM_CFFDUMP=str(O/'tools/bin/cffdump')) if name=='rust' else env
            proc=subprocess.run(cmd,env=child,cwd=N,stdout=dest,stderr=subprocess.STDOUT)
        text=log.read_text(errors='replace')
        if proc.returncode or 'ERROR: AddressSanitizer' in text or 'runtime error:' in text:
            raise SystemExit(f'Failed {log}\n{text[-1300:]}')
        print('PASS',name,flush=True)
        return text

    if not (O/'tools/bin/cffdump').is_file():
        print('No external cffdump. The upstream Frame2 test checks emission only.')
    run('headers',python,'tools/verify_mesa_pin.py')
    run('schema',python,'tools/verify_schemas.py')
    missing=['tier1_verifies_real_7_golden_raw_files_and_marks_tile_probe_unsupported',
             'tier3_streams_metal_trace_honestly']
    if not args.loopback:
        missing+=['rpc_client_chunks_17mib_bo_read_across_multiple_frames',
                  'live_mode_without_drm_rejects_bo_alloc_with_unsupported_contract7',
                  'mock_mode_session_bo_hang_coredump_reset_and_disconnect_cleanup']
    print('Filtered (external 740 fixtures or local TCP):',*missing)
    run('rust','cargo','test','--offline','--locked','--workspace','--features','host-mock',
        '--','--test-threads=2',*(item for name in missing for item in ('--skip',name)))
    run('air',python,'cpp/air-to-nir/tools/test_x2_85_air.py','--sanitize','--msl-compiler','in-process',
        '--mesa-src',O/'mesa-src','--mesa-build',O/'mesa-host','--out',O/'air-sanitized')
    run('build',python,TOOLS/'build.py')
    run('objc',python,TOOLS/'test_objc_host.py')
    run('objc-air',python,TOOLS/'test_objc_air.py')
    run('compare',python,TOOLS/'test_compare.py',O/'surface/x2-compare')
    run('pipe',python,TOOLS/'test_pair.py')
    replay=[]
    if args.platform_host:
        run('probe',python,TOOLS/'x285_host_probe.py')
        run('bo',python,'rust/backend-xnu-adreno/tests/run_surface_host.py')
        matrix=run('matrix',python,TOOLS/'test_render_host.py')
        print(matrix.splitlines()[-1],flush=True)
        captures=Path(matrix.splitlines()[0].removeprefix('Host artifacts: '))
        replay=['--replay-dir',captures]
        if args.bo_capture:
            run('bo-audit',python,TOOLS/'audit_bo.py','--capture-host')
        elif args.verify_bo:
            run('bo-audit',python,TOOLS/'audit_bo.py','--verify',args.verify_bo.resolve())
    run('pm4',python,'cpp/pm4-a740/tests/run_x2_85.py','--mesa-xml',
        N.parent/'mesa/src/freedreno/registers/adreno/a6xx.xml',*replay)
    if args.platform_host:
        run('package',python,TOOLS/'package.py','--test')
    print('Host checks complete. No live service, GPU or rasterized pixels tested.')


if __name__=='__main__':
    main()
