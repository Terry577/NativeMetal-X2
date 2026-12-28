#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Prepare host Mesa from local checkouts. Network use is limited to missing build tools."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import venv

W = Path(__file__).resolve().parents[3]
U, O = W/'UniXNU', W/'.build'
src, build = O/'mesa-src', O/'mesa-host'
pin = json.loads((U/'scripts/data/adreno-compiler-inputs.json').read_text())
def run(*cmd, cwd=W):
    subprocess.run(cmd, cwd=cwd, check=True)

def check_sources():
    for path, rev in [(U,'45d3308c932cc32ee3b604900ed4e347a4ba59d1'),(W/'mesa',pin['mesa']['commit'])]:
        if subprocess.check_output(['git','rev-parse','HEAD'],cwd=path,text=True).strip()!=rev:
            sys.exit('Wrong reference checkout: '+str(path))
        run('git','diff','--exit-code','HEAD','--',cwd=path)
    if not src.exists():
        run('git','clone','--no-local','--depth','1',(W/'mesa').as_uri(),src)
        for patch in pin['patches']:
            run('git','apply','--whitespace=nowarn',U/patch,cwd=src)
    if subprocess.check_output(['git','rev-parse','HEAD^{tree}'],cwd=src,text=True).strip()!=pin['mesa']['tree']:
        sys.exit('Mesa source tree does not match pin')
    sys.path.insert(0,str(U/'scripts'))
    from mesa_patch_identity import validate_recorded_patches
    with tempfile.TemporaryDirectory(dir=O) as name:
        root=Path(name)
        (root/'.cache').mkdir()
        for patch in pin['patches']:
            (root/patch).parent.mkdir(parents=True,exist_ok=True)
            shutil.copyfile(U/patch,root/patch)
        validate_recorded_patches(root,src,pin)
    print('Verified Mesa tree and',len(pin['patches']),'patches',flush=True)

def main():
    for d in ['tmp','logs','cache','modules']:
        (O/d).mkdir(parents=True,exist_ok=True)
    os.environ.update(TMPDIR=str(O/'tmp')+'/', CLANG_MODULE_CACHE_PATH=str(O/'modules'),
                      XDG_CACHE_HOME=str(O/'cache'),PIP_CACHE_DIR=str(O/'cache/pip'),
                      BISON_PKGDATADIR=str(O/'tools/share/bison'),CC='clang',CXX='clang++',
                      SDKROOT=subprocess.check_output(['xcrun','--sdk','macosx','--show-sdk-path'],text=True).strip())
    sys.dont_write_bytecode=True
    check_sources()
    py=O/'py/bin/python'
    if not py.exists():
        venv.create(O/'py',with_pip=True)
    if not (O/'py/bin/ninja').is_file() or not (O/'py/bin/meson').is_file():
        run(py,'-m','pip','install','-r',U/'scripts/requirements-adreno-compiler.txt','ninja==1.13.2')
    os.environ['PATH']=str(O/'py/bin')+':'+str(O/'tools/bin')+':'+os.environ['PATH']
    if not (O/'tools/bin/bison').is_file():
        tar=O/'bison-3.8.2.tar.xz'
        if not tar.exists():
            run('curl','-fLsS',pin['bison']['url'],'-o',tar)
        if hashlib.sha256(tar.read_bytes()).hexdigest()!=pin['bison']['sha256']:
            sys.exit('Bison checksum mismatch')
        run('tar','-xf',tar,cwd=O)
        d=O/'bison-3.8.2'
        run('./configure','--prefix=/','--disable-nls','--disable-dependency-tracking',cwd=d)
        run('make','-j2',cwd=d)
        run('make','DESTDIR=../tools','install',cwd=d)
    if not (build/'build.ninja').is_file():
        opts = ('-Dgallium-drivers= -Dvulkan-drivers=freedreno -Dfreedreno-kmds=darwin '
                '-Dplatforms=macos -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dopengl=false '
                '-Dgles1=disabled -Dgles2=disabled -Dllvm=disabled -Dshared-glapi=disabled '
                '-Dxmlconfig=disabled -Dshader-cache=enabled -Dtools= -Dbuild-tests=false '
                '-Dvideo-codecs= -Dvulkan-layers= -Dlibunwind=disabled -Dlmsensors=disabled '
                '-Dvalgrind=disabled -Dexpat=disabled -Dzstd=disabled -Dbuildtype=release -Db_ndebug=true')
        run('meson','setup',build,src,'--wrap-mode=nodownload','-Dtu-darwin-abi-dir='+str(U/'drivers/Adreno740'),*opts.split())
    import ast
    module=ast.parse((U/'scripts/build-native-metal-plugin.py').read_text())
    libs=next(ast.literal_eval(node.value) for node in module.body if isinstance(node,ast.Assign)
              and getattr(node.targets[0],'id',None)=='MESA_COMPILER_ARCHIVES')
    run('ninja','-j2','-C',build,*libs)
    print(len(libs),'compiler archives ready')
if __name__=='__main__':
    main()
