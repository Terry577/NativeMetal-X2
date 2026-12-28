#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make a local, versioned arm64 kit and check an extracted copy. No device access."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

TOOLS=Path(__file__).resolve().parent
REPO=TOOLS.parents[1]
WORK=REPO.parent
OUT=WORK/'.build'
ARTIFACTS=OUT/'surface'
BUNDLE='NativeMetalX285.bundle'
NAME='NativeMetal-X2-85-M3-arm64'
FILES=['surface_bo','x2-inspect','x2-render','x2-compare','x2-turnip','x2-85-replay',
       'render.metallib',BUNDLE+'/Contents/Info.plist',BUNDLE+'/Contents/MacOS/NativeMetalX285',
       BUNDLE+'/Contents/_CodeSignature/CodeResources']


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(root):
    subprocess.run([root/'run-surface.sh','--check'],cwd=root,check=True)
    for tool,args in [('run-surface.sh',[]),('run-surface.sh',['--unknown']),
                      ('x2-inspect',['--host']),('x2-render',['--host','64','64','1','same','bgra','immediate']),
                      ('surface_bo',['--host']),('x2-turnip',['--host','64','64','1','same','bgra','immediate'])]:
        proc=subprocess.run([root/tool,*args],cwd=root,capture_output=True,timeout=10)
        if proc.returncode not in (1,2):
            raise SystemExit(f'Unexpected {tool} exit {proc.returncode} without a live mode/fixture')
    if any(p.is_dir() for p in root.glob('run-*')):
        raise SystemExit('Unexpected live-mode run directory')


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--test',action='store_true',help='exercise packaging in an isolated temporary directory only')
    args=ap.parse_args()
    commit=subprocess.check_output(['git','rev-parse','HEAD'],cwd=REPO,text=True).strip()
    if not args.test and subprocess.check_output(['git','status','--porcelain'],cwd=REPO):
        raise SystemExit('Commit and verify the sources before recording a kit revision')
    with tempfile.TemporaryDirectory(dir=OUT) as td:
        folder=Path(td)
        package=folder/NAME
        for name in FILES:
            source=ARTIFACTS/name
            if source.is_symlink() or not source.resolve().is_relative_to(ARTIFACTS.resolve()):
                raise SystemExit('Unexpected artifact path')
            (package/name).parent.mkdir(exist_ok=True,parents=True)
            shutil.copy2(source,package/name)
        for tool in ('run-surface.sh','render-pair.sh'):
            shutil.copy2(TOOLS/tool,package/tool)
        shutil.copyfile(REPO/'docs/x2-first-run.md',package/'READ-ME-FIRST.md')
        shutil.copyfile(REPO/'docs/adreno-platform.md',package/'platform.md')
        shutil.copyfile(WORK/'mesa/docs/license.rst',package/'Mesa-license.rst')
        (package/'BUILD.txt').write_text(
            f'NativeMetal-X2 {commit}\n'
            'Qualcomm Adreno X2-85 offscreen only, arm64 macOS 27.2+\n'
            'Mesa 85fda3b36405bcaea8bffc64aa4f2651dc90770d with UniXNU 45d3308c patches\n'
            'Application client reference 6c5b0e19. No live verification at packaging time.\n')
        files=sorted(p for p in package.rglob('*') if p.is_file())
        (package/'SHA256SUMS').write_text(''.join(f'{digest(p)}  {p.relative_to(package)}\n' for p in files))
        archive=folder/(NAME+'.zip')
        with zipfile.ZipFile(archive,'x',compression=zipfile.ZIP_DEFLATED,compresslevel=6) as z:
            for p in files+[package/'SHA256SUMS']:
                z.write(p,p.relative_to(folder))
        extracted=folder/'extracted'
        subprocess.run(['unzip','-q',archive,'-d',extracted],check=True)
        root=extracted/NAME
        verify(root)
        # Negative control affects only an extracted copy inside this self-test.
        (root/'render.metallib').write_bytes(b'invalid')
        failed=subprocess.run([root/'run-surface.sh','--check'],cwd=root,capture_output=True,text=True)
        if not failed.returncode or 'render.metallib: FAILED' not in failed.stdout:
            raise SystemExit('Bad archive not rejected')
        print('PASS extracted kit, no-mode guards, missing fixture, checksum rejection')
        if not args.test:
            dest=WORK/f'{NAME}-{commit[:8]}.zip'
            if dest.exists():
                raise SystemExit('Already packaged: '+str(dest))
            archive.rename(dest)
            print('SHA256',digest(dest),dest)


if __name__=='__main__':
    main()
