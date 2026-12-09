"""Build the optional X9U test package's Android HTP bridge and model stage."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / 'dm/gfx/vk_android/vela'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('ndk', 'vulkan-headers', 'vela-provider', 'qnn-sdk', 'runtime', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--models', type=Path, help='Directory of Vela v81 QNN graphs (defaults to runtime/fsr4)')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        vendor = work / 'vendor'
        for line in (SOURCE / 'provider-files.tsv').read_text().splitlines():
            digest, src, dst = line.split('\t')
            data = (args.vela_provider / src).read_bytes()
            if hashlib.sha256(data).hexdigest() != digest:
                raise ValueError(f'Unexpected provider revision for {src}')
            target = vendor / dst
            target.parent.mkdir(exist_ok=True, parents=True)
            target.write_bytes(data)
        subprocess.run(['git', 'apply', '-C1', SOURCE / 'provider.patch'], cwd=vendor, check=True)
        cxx = next((args.ndk / 'toolchains/llvm/prebuilt').glob('*/bin/aarch64-linux-android33-clang++'))
        lib = args.out / 'jniLibs/arm64-v8a'
        lib.mkdir(exist_ok=True, parents=True)
        subprocess.run([cxx, '-std=c++20', '-O2', '-Wno-missing-field-initializers', '-fPIC',
                        '-shared', '-fvisibility=hidden', '-static-libstdc++', '-Wl,-z,max-page-size=16384',
                        '-Wl,--no-undefined', '-I', work, '-I', args.vulkan_headers / 'include',
                        '-I', args.qnn_sdk / 'include/QNN', SOURCE / 'bridge.cpp', '-ldl', '-llog',
                        '-o', lib / 'libbanana_vela.so'], check=True)
    for name in ('QnnHtp', 'QnnSystem', 'QnnHtpV81', 'QnnHtpV81Skel', 'QnnHtpV81Stub', 'QairtHtpV81Skel'):
        shutil.copy2(args.runtime / 'lib' / f'lib{name}.so', lib)
    payload = args.out / 'assets/vela'
    payload.mkdir(exist_ok=True, parents=True)
    models = args.models or args.runtime / 'fsr4'
    for name in ('nf4_k1h', 'nf4_k1h_360', 'nf4_k1h_720_1440p', 'nf4up_k1h', 'nf4up_k1h_360', 'nf4up_k1h_452'):
        shutil.copy2(models / (name + '.bin'), payload)
    shutil.copytree(args.runtime / 'fsr4/fg', payload / 'fg', dirs_exist_ok=True)
    source = args.vela_provider / 'vela_assets/fsr411/general'
    for capacity in ('1080', '2160'):
        for tier in ('performance', 'ultraperf'):
            target = payload / 'general' / capacity / tier
            shutil.copytree(source / capacity / tier, target, dirs_exist_ok=True)
            if capacity == '2160':
                # Full-resolution prepass and scratch layout, with the matching split K2 postpass.
                # K1 is part of the HTP graph. K2 reads its dense output at the frame's row pitch.
                for name in ('pass-27.spv', 'pass-28.spv'):
                    shutil.copy2(source / '1080' / tier / name, target)
    glslc = next((args.ndk / 'shader-tools').glob('*/glslc'))
    subprocess.run([glslc, '--target-env=vulkan1.2', '-O', SOURCE / 'tensor_tile.comp',
                    '-o', payload / 'tensor_tile.spv'], check=True)


if __name__ == '__main__':
    main()
