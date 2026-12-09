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
    shutil.copy2(args.runtime / 'fsr4/nf4_k1h.bin', payload)
    for subdir in ('general/1080/performance', 'fg'):
        shutil.copytree(args.runtime / 'fsr4' / subdir, payload / subdir, dirs_exist_ok=True)


if __name__ == '__main__':
    main()
