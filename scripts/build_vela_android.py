"""Build the optional X9U test package's Android HTP bridge and model stage."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / 'dm/gfx/vk_android/vela'
MLFI_MODEL = 'mlfi_fg2_192_s160_3lvl_u8.bin'
RIFE_MODEL = 'rife415_lite_288x160_pyr_gs16_b23.bin'


def stage_framegen(source, graph, target, compiler, rife):
    """Stage only the SDR 2x optical-flow path from Vela v0.25.1."""
    shaders = {
        'pack_mlfi_qrgb': ('6cb28cff364b3504224b0ffb907c884bc38bab7a9c2162fde8daa2fe4748c378', '0:0'),
        'pack_rife': ('e6b7fd5711f9ba0e534243f29c96587c5d0441184b74e728254c460514454a56', '0:0 1:0'),
        'decode_mlfi_s1': ('84d7232d56d86bf731a8caf3654ebc6ff6ffa524859a52e78ed7a4829457af53', '0:0'),
        'decode_rife': ('c40dc7154f48a8bc1d317f6d00662497efb5feeade930f63c15bfcbaa6a042df', ''),
        'warp_mlfi': ('c444a30b4d3609202a9f2b953f2a95a6c65fefdff6e29ef787ad48c61b1216cc', '0:1 1:0 2:1 3:1 4:0'),
    }
    digest = '860048601760ffb329f37e7cd37c3ee028cdc53fc79796beeb6aa460bb24b071'
    if not rife:
        digest = 'c5ef16bf1719abbc97d68aed1193d1693992a159cc9e95f722e98bd30a1d3b3f'
        del shaders['pack_rife'], shaders['decode_rife']
        shaders.update({
            'pack_mlfi_fused': ('bc6d95de60e2cfa430304b10349b2eafd51985cdf1cef8e315b8cde4dfbe5b05', '0:0'),
            'decode_mlfi_s3': ('ef4b14eedef5dc8489a3340eebf5e72243093334af0dcde93d7c3c914e278a9a', ''),
            'warp_mlfi': (shaders['warp_mlfi'][0], '0:0 1:0 2:1 3:1 4:0'),
        })
    if hashlib.sha256(graph.read_bytes()).hexdigest() != digest:
        raise ValueError(f'Unexpected Package 40 v81 graph: {graph.name}')
    target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        intermediate = Path(tmp) / 'shader.spv'
        for name, (digest, constants) in shaders.items():
            src = source / 'npu-layer/npufg/shaders' / (name + '.comp')
            if hashlib.sha256(src.read_bytes()).hexdigest() != digest:
                raise ValueError(f'Unexpected Vela v0.25.1 shader: {name}')
            subprocess.run([compiler, '--target-env=vulkan1.2', '-O', src, '-o', intermediate], check=True)
            specialize = ['--set-spec-const-default-value', constants, '--freeze-spec-const', '--fold-spec-const-op-composite'] if constants else []
            spv = target / (name + '.spv')
            subprocess.run([compiler.with_name('spirv-opt'), *specialize, '-O', intermediate, '-o', spv], check=True)
            subprocess.run([compiler.with_name('spirv-val'), '--target-env', 'vulkan1.2', spv], check=True)
    shutil.copy2(graph, target / (RIFE_MODEL if rife else MLFI_MODEL))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('ndk', 'vulkan-headers', 'vela-provider', 'qnn-sdk', 'runtime', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--models', type=Path, help='Directory of Vela v81 QNN graphs (defaults to runtime/fsr4)')
    parser.add_argument('--rife-source', type=Path, help='Vela v0.25.1 checkout for optional RIFE 2x')
    parser.add_argument('--rife-graph', type=Path, help='Package 40 HTP v81 RIFE 4.15 Lite 288x160 graph')
    parser.add_argument('--mlfi-graph', type=Path, help='Package 40 HTP v81 MLFI FG2 Fast 192x112 graph')
    args = parser.parse_args()
    if args.mlfi_graph and not args.rife_source:
        parser.error('--mlfi-graph requires the v0.25.1 shader source')
    if bool(args.rife_source) != bool(args.rife_graph):
        parser.error('--rife-source and --rife-graph must be supplied together')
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
    fg = payload / 'fg'
    if args.mlfi_graph:
        if (fg / 'mlfi_fused.bin').exists():
            parser.error('Use a fresh stage to replace legacy MLFI')
    else:
        if (fg / 'mlfi').exists():
            parser.error('Use a fresh stage for legacy MLFI')
        shutil.copytree(args.runtime / 'fsr4/fg', fg, dirs_exist_ok=True)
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
    rife = payload / 'fg/rife'
    if args.rife_source:
        stage_framegen(args.rife_source, args.rife_graph, rife, glslc, True)
        if args.mlfi_graph:
            stage_framegen(args.rife_source, args.mlfi_graph, fg / 'mlfi', glslc, False)
    elif rife.exists():
        parser.error('Use a fresh output directory for a stage without RIFE')
    subprocess.run([glslc, '--target-env=vulkan1.2', '-O', SOURCE / 'tensor_tile.comp',
                    '-o', payload / 'tensor_tile.spv'], check=True)


if __name__ == '__main__':
    main()
