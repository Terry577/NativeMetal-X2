#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build an isolated arm64 plugin with the local Mesa compiler, without installation."""
import argparse
import concurrent.futures
import hashlib
import os
import plistlib
import subprocess
from pathlib import Path

N = Path(__file__).resolve().parents[2]
W = N.parent
O = W / '.build'
def run(*cmd):
    print('+', *cmd, flush=True)
    subprocess.run(cmd, check=True)

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--reference', action='store_true')
    parser.add_argument('--clean-objects', action='store_true')
    args = parser.parse_args()
    root = W/'NativeMetal-A840' if args.reference else N
    obj = O/('base-obj' if args.reference else 'x2-obj')
    target = O/('base-target' if args.reference else 'x2-target')
    out = O/('reference' if args.reference else 'surface')
    name = 'ReferenceA840' if args.reference else 'NativeMetalX285'
    contents = out/(name+'.bundle')/'Contents'
    binary = contents/'MacOS'/name
    for d in [obj, binary.parent, O/'tmp', O/'modules', O/'cache', O/'cargo']:
        d.mkdir(parents=True,exist_ok=True)
    os.environ.update(TMPDIR=str(O/'tmp')+'/', CARGO_HOME=str(O/'cargo'),
                      CARGO_TARGET_DIR=str(target), CARGO_BUILD_JOBS='2',
                      CLANG_MODULE_CACHE_PATH=str(O/'modules'), XDG_CACHE_HOME=str(O/'cache'))
    sdk = Path(subprocess.check_output(['xcrun','--sdk','macosx','--show-sdk-path'],text=True).strip())
    pm = root/'cpp/pm4-a740'
    air = root/'cpp/air-to-nir'
    fe = root/'objc/NativeAdrenoMetalV2'
    m = O/'mesa-src'
    b = O/'mesa-host'
    archives = [b/x for x in (
        'src/freedreno/ir3/libfreedreno_ir3.a','src/freedreno/isa/libir3encode.a',
        'src/freedreno/isa/libir3decode.a','src/freedreno/common/libfreedreno_common.a',
        'src/freedreno/fdl/libfreedreno_layout.a','src/compiler/spirv/libvtn.a',
        'src/compiler/nir/libnir.a','src/compiler/libcompiler.a','src/compiler/isaspec/libisaspec.a',
        'src/util/libmesa_util.a','src/c11/impl/libmesa_util_c11.a','src/util/libmesa_util_simd.a',
        'src/util/blake3/libblake3.a','src/util/libxmlconfig.a')]
    if not all(a.is_file() for a in archives):
        raise SystemExit('Missing Mesa compiler archives. Run tools/x2/prepare.py first.')
    common = ['clang++','-arch','arm64','-mmacosx-version-min=27.0','-isysroot',str(sdk),
              '-std=c++20','-O2','-DNDEBUG','-Wall','-Wextra','-Wno-missing-field-initializers',
              '-I',root/'schema/include','-I',pm/'include','-I',pm/'third_party/mesa-registers/generated',
              '-I',air/'include','-I',air/'src','-I',fe]
    if not args.reference:
        common += ['-DNM_ADRENO_X2_85=1']
    flags = ['-DHAVE_FUNC_ATTRIBUTE_PACKED=1','-DNM_AIR_HAS_MESA=1','-DUTIL_ARCH_LITTLE_ENDIAN=1',
             '-DUTIL_ARCH_BIG_ENDIAN=0','-DHAVE_PTHREAD=1','-DHAVE_TIMESPEC_GET=1','-DHAVE_STRUCT_TIMESPEC=1']
    for d, dirs in [(m,['include','src','src/compiler','src/compiler/nir','src/compiler/spirv',
                         'src/freedreno','src/freedreno/common','src/freedreno/ir3']),
                    (b,['src','src/compiler','src/compiler/nir','src/compiler/spirv','src/freedreno/ir3','src/freedreno/isa'])]:
        for x in dirs:
            flags += ['-isystem',d/x]
    def compile_one(src):
        dst = obj/(src.name+'.o')
        opts = common + (['-fobjc-arc','-Wno-deprecated-declarations'] if src.suffix=='.mm'
                         else flags if air in src.parents else [])
        h = hashlib.sha256(str(opts).encode())
        for path in [src,*sorted(headers)]:
            h.update(path.read_bytes())
        stamp = dst.with_suffix('.stamp')
        if args.clean_objects or not (dst.exists() and stamp.exists() and stamp.read_text()==h.hexdigest()):
            run(*opts,'-c',src,'-o',dst)
            stamp.write_text(h.hexdigest())
        return dst
    def rust():
        run('cargo','build','--offline','--locked','--release','--manifest-path',root/'Cargo.toml','-p','native-metal-v2-ffi')
        return target/'release/libnative_metal_v2_ffi.a'
    headers = [x for directory in (root/'schema/include',pm/'include',fe,air/'include',air/'src')
               for x in directory.rglob('*') if x.suffix in ('.h','.hpp','.inc')]
    inputs = [fe/'NativeAdrenoMetalV2.mm',*sorted((air/'src').glob('*.cpp')),*sorted((pm/'src').glob('*.cpp'))]
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        jobs = [pool.submit(rust),*(pool.submit(compile_one,src) for src in inputs)]
        libs = [f.result() for f in jobs]
    run('clang++','-arch','arm64','-mmacosx-version-min=27.0','-isysroot',sdk,'-bundle',
        '-F',sdk/'System/Library/PrivateFrameworks',*libs[1:],libs[0],*archives,
        '-Wl,-dead_strip','-lobjc','-lz','-framework','Foundation','-framework','Metal',
        '-framework','IOSurface','-framework','IOGPU','-framework','IOKit','-o',binary)
    info = dict(CFBundleExecutable=name,CFBundleIdentifier='local.nativemetal.'+name,
                CFBundleVersion='1',CFBundlePackageType='BNDL',LSMinimumSystemVersion='27.0',
                NSPrincipalClass='NativeAdrenoMetalDevice' if args.reference else 'AdrenoX285MetalDevice')
    (contents/'Info.plist').write_bytes(plistlib.dumps(info))
    run('codesign','--force','--sign','-','--timestamp=none',contents.parent)
    run('codesign','--verify','--strict',contents.parent)
    if not args.reference:
        run('clang++','-std=c++20','-fobjc-arc','-I',root/'schema/include',
            '-framework','Foundation','-framework','Metal','-framework','IOKit',
            root/'tools/x2/inspect.mm','-o',out/'x2-inspect')
        run(out/'x2-inspect','--load')
    deps = subprocess.check_output(['otool','-L',binary],text=True)
    print(deps)
    if any(x in deps.lower() for x in ['vulkan','turnip','libllvm','metal2vulkan']):
        raise SystemExit('Unexpected linked rendering or compiler dependency')
if __name__ == '__main__':
    main()
