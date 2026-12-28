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

def build_tools(obj, out):
    tools = N/'tools/x2'
    pm = N/'cpp/pm4-a740'
    cpp = ['clang++','-arch','arm64','-mmacosx-version-min=27.2','-std=c++20','-O2']
    strict = ['-Wall','-Wextra','-Werror']
    for output, src, flags in [
        ('x2-inspect','inspect.mm',[]),
        ('x2-render','render.mm',[]),
        ('x2-turnip','render.mm',['-DX2_TURNIP_REFERENCE=1'])]:
        run(*cpp,*strict,'-fobjc-arc','-I',N/'schema/include',*flags,
            '-framework','Foundation','-framework','Metal','-framework','IOKit',
            tools/src,'-o',out/output)
        undefined = subprocess.check_output(['nm','-u',out/output], text=True)
        if ('MTLCreateSystemDefaultDevice' in undefined) != (output=='x2-turnip'):
            raise SystemExit('Unexpected default device dependency for '+output)
    run(*cpp,*strict,'-Wconversion',tools/'compare.cpp','-lz','-o',out/'x2-compare')
    run(*cpp,'-I',N/'schema/include','-I',pm/'include','-I',pm/'third_party/mesa-registers/generated',
        pm/'tests/x2_85_replay.cpp',*(obj/(p.name+'.o') for p in sorted((pm/'src').glob('*.cpp'))),
        '-o',out/'x2-85-replay')
    msl = O/'msl'
    msl.mkdir(exist_ok=True)
    run(*cpp,'-fblocks','-framework','Metal',N/'cpp/air-to-nir/tools/compile_msl_host.cpp',
        '-o',msl/'compile_msl_host')
    subprocess.run([msl/'compile_msl_host',tools/'render.metal',out/'render.metallib'],
                   check=True,cwd=msl)
    for name in ['x2-inspect','x2-render','x2-turnip','x2-compare','x2-85-replay']:
        run('lipo','-verify_arch','arm64',out/name)
        run('codesign','--verify','--strict',out/name)
    run(out/'x2-inspect','--load')

def main():
    parser = argparse.ArgumentParser()
    controls = parser.add_mutually_exclusive_group()
    controls.add_argument('--reference', action='store_true')
    controls.add_argument('--reference-compat', action='store_true',
                          help='Build A840 with only the public NIR compatibility change in a temporary TU')
    parser.add_argument('--clean-objects', action='store_true')
    args = parser.parse_args()
    if args.reference_compat:
        args.reference = True
    root = W/'NativeMetal-A840' if args.reference else N
    if args.reference:
        if subprocess.check_output(['git','rev-parse','HEAD'],cwd=root,text=True).strip()!='5620c1960cfd2d2fb6588a87cbf409ea61e52134':
            raise SystemExit('Unexpected A840 checkout')
        run('git','-C',root,'diff','--exit-code','HEAD','--')
    obj = O/('base-obj' if args.reference else 'x2-obj')
    target = O/('base-target' if args.reference else 'x2-target')
    out = O/('reference' if args.reference else 'surface')
    name = 'ReferenceA840' if args.reference else 'NativeMetalX285'
    if args.reference_compat:
        name = 'PublicNirA840'
        obj = O/'base-compat-obj'
        out = O/'reference-compat'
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
    common = ['clang++','-arch','arm64','-mmacosx-version-min=27.2','-isysroot',str(sdk),
              '-std=c++20','-O2','-DNDEBUG','-Wall','-Wextra','-Wno-missing-field-initializers',
              '-I',root/'schema/include','-I',pm/'include','-I',pm/'third_party/mesa-registers/generated',
              '-I',air/'include','-I',air/'src','-I',fe]
    if not args.reference:
        common += ['-Werror','-DNM_ADRENO_X2_85=1']
    flags = ['-DHAVE_FUNC_ATTRIBUTE_PACKED=1','-DNM_AIR_HAS_MESA=1','-DUTIL_ARCH_LITTLE_ENDIAN=1',
             '-DUTIL_ARCH_BIG_ENDIAN=0','-DHAVE_PTHREAD=1','-DHAVE_TIMESPEC_GET=1','-DHAVE_STRUCT_TIMESPEC=1']
    for d, dirs in [(m,['include','src','src/compiler','src/compiler/nir','src/compiler/spirv',
                         'src/freedreno','src/freedreno/common','src/freedreno/ir3']),
                    (b,['src','src/compiler','src/compiler/nir','src/compiler/spirv','src/freedreno/ir3','src/freedreno/isa'])]:
        for x in dirs:
            flags += ['-isystem',d/x]
    compiler = subprocess.check_output(['clang++','--version'])
    def compile_one(src):
        dst = obj/(src.name+'.o')
        opts = common + (['-fobjc-arc','-Wno-deprecated-declarations'] if src.suffix=='.mm'
                         else flags if air in src.parents or src.name=="ir3_pipeline.cpp" else [])
        # Clang tracks generated Mesa headers as well as the public C/C++ contracts.
        stamp = dst.with_suffix('.stamp')
        deps = dst.with_suffix('.d')
        import shlex
        def fingerprint():
            h = hashlib.sha256(compiler + str(opts).encode())
            if not deps.exists():
                return None
            raw = deps.read_text().replace(chr(92) + "\n", " ")
            for name in shlex.split(raw.split(":", 1)[1]):
                path = Path(name)
                if not path.is_file():
                    return None
                h.update(name.encode())
                h.update(path.read_bytes())
            return h.hexdigest()
        if args.clean_objects or not (dst.exists() and stamp.exists() and stamp.read_text()==fingerprint()):
            run(*opts,'-MD','-MF',deps,'-c',src,'-o',dst)
            stamp.write_text(fingerprint())
        return dst
    def rust():
        run('cargo','build','--offline','--locked','--release','--manifest-path',root/'Cargo.toml','-p','native-metal-v2-ffi')
        return target/'release/libnative_metal_v2_ffi.a'
    inputs = [fe/'NativeAdrenoMetalV2.mm',*sorted((air/'src').glob('*.cpp')),*sorted((pm/'src').glob('*.cpp'))]
    if args.reference_compat:
        # No modified reference checkout. Verify that the only injected
        # change is the missing optional NIR pass probe, not any X2 support.
        upstream = air/'src/ir3_pipeline.cpp'
        original = upstream.read_text()
        anchor = '    nir_lower_small_const_arrays(nir, 16);'
        probe = (N/'cpp/air-to-nir/src/ir3_pipeline.cpp').read_text()
        compat = probe[probe.index('    // iceland'):probe.index('    nir_opt_find_array_copies(nir);')]
        if original.count(anchor)!=1 or compat.count('nir_lower_small_const_arrays')!=2 or len(compat)>600:
            raise SystemExit('Incompatible public Mesa pass probe')
        replacement = obj/upstream.name
        replacement.write_text(original.replace(anchor,compat.rstrip()))
        inputs[inputs.index(upstream)] = replacement
        print('A840 CONTROL: only optional NIR pass probe injected in '+str(replacement))
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        jobs = [pool.submit(rust),*(pool.submit(compile_one,src) for src in inputs)]
        libs = [f.result() for f in jobs]
    run('clang++','-arch','arm64','-mmacosx-version-min=27.2','-isysroot',sdk,'-bundle',
        '-F',sdk/'System/Library/PrivateFrameworks',*libs[1:],libs[0],*archives,
        '-Wl,-dead_strip','-lobjc','-lz','-framework','Foundation','-framework','Metal',
        '-framework','IOSurface','-framework','IOGPU','-framework','IOKit','-o',binary)
    info = dict(CFBundleExecutable=name,CFBundleIdentifier='local.nativemetal.'+name,
                CFBundleVersion='1',CFBundlePackageType='BNDL',LSMinimumSystemVersion='27.2',
                NSPrincipalClass='NativeAdrenoMetalDevice' if args.reference else 'AdrenoX285MetalDevice')
    (contents/'Info.plist').write_bytes(plistlib.dumps(info))
    run('codesign','--force','--sign','-','--timestamp=none',contents.parent)
    run('codesign','--verify','--strict',contents.parent)
    if not args.reference:
        build_tools(obj,out)
    deps = subprocess.check_output(['otool','-L',binary],text=True)
    print(deps)
    if any(x in deps.lower() for x in ['vulkan','turnip','libllvm','metal2vulkan']):
        raise SystemExit('Unexpected linked rendering or compiler dependency')
if __name__ == '__main__':
    main()
