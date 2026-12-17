"""Build the optional X9U test package's Android HTP bridge and model stage."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[1] / 'dm/gfx/vk_android/vela'
MLFI_MODEL = 'mlfi_fg2_192_s160_3lvl_u8.bin'
MLFI_DIGEST = 'c5ef16bf1719abbc97d68aed1193d1693992a159cc9e95f722e98bd30a1d3b3f'

# Package 40 fsr4.wpack compiled for SM8850 using the OEM QNN HTP backend.
SR_MODELS = {
    'nf4_k1h.bin': '895841949fa8b829e1faab66124f195541f23c3877c996ab16502f60a034e238',
    'nf4_k1h_360.bin': '785ee60ddc5e0f99a27471509d24d1630ad1c03fbea34e62e771d244cbc7d3bb',
    'nf4_k1h_720_1440p.bin': '02fc44c4acbe8d882a5e57433839054ac5cdb711cdee6431f65f4f4433c295ba',
    'nf4up_k1h.bin': '1715ac524e947a468b0277f7285ce4952bd70f628bae195e0bb24f2f7df6f49f',
    'nf4up_k1h_360.bin': '25e03c3fa0a2c04a36b3b9bca6b6612ed8b90685a0bbda8b90dbe77a7e00d70b',
    'nf4up_k1h_452.bin': '23026038ebc94ff3b3e76459b9f466fc029f0ed488cd46b7a9d3165aa1152c66',
}


def verify_graph(graph, digest):
    if hashlib.sha256(graph.read_bytes()).hexdigest() != digest:
        raise ValueError(f'Unexpected Package 40 v81 graph: {graph.name}')


# FG2 packs both frames into one tensor with Vela's shared fused input shader.
FG_SHADERS = {
    'pack_mlfi_qrgb': ('6cb28cff364b3504224b0ffb907c884bc38bab7a9c2162fde8daa2fe4748c378', '0:0'),
    'pack_mlfi_fused': ('bc6d95de60e2cfa430304b10349b2eafd51985cdf1cef8e315b8cde4dfbe5b05', '0:0'),
    'decode_mlfi_s1': ('a7547017fdeb2fc88f76f76a605c2461318075373ef26920ee6fa6befe4883db', '0:0 1:0'),
    'decode_mlfi_s3': ('ef4b14eedef5dc8489a3340eebf5e72243093334af0dcde93d7c3c914e278a9a', ''),
    'edge_snap480': ('69927bd32f676572c4113af353e85d217859c609bbd2fc6aadc24eea3706a5dc', ''),
    'warp_mlfi': ('ac8c3cb5088ae500292272ae6c3f6cd601b55c8d646682e99e2eb6c6020920a9', '0:0 1:0 2:1 3:1 4:0'),
}


# The 2x midpoint module freezes SPEC_IS_3X off. Instant uses the same
# verified source with arbitrary-time warp enabled for t=1.5.
PREDICT = 'warp_predict.spv'


def stage_framegen(source, graph, fg, compiler):
    """Stage Vela v0.28.0 SDR 2x interpolation for MLFI FG2."""
    target = fg / 'mlfi'
    target.mkdir(parents=True, exist_ok=True)
    for name, flags in [('activity.spv', []), ('activity_detail.spv', ['-DFG_DETAIL'])]:
        activity = fg / name
        subprocess.run([compiler, '--target-env=vulkan1.2', '-O', *flags, SOURCE / 'fg_activity.comp', '-o', activity], check=True)
        subprocess.run([compiler.with_name('spirv-val'), '--target-env', 'vulkan1.2', activity], check=True)
    with tempfile.TemporaryDirectory() as tmp:
        intermediate = Path(tmp) / 'shader.spv'
        for name, (digest, constants) in FG_SHADERS.items():
            src = source / 'npu-layer/npufg/shaders' / (name + '.comp')
            if hashlib.sha256(src.read_bytes()).hexdigest() != digest:
                raise ValueError(f'Unexpected Vela v0.28.0 shader: {name}')
            subprocess.run([compiler, '--target-env=vulkan1.2', '-O', src, '-o', intermediate], check=True)
            specialize = ['--set-spec-const-default-value', constants, '--freeze-spec-const', '--fold-spec-const-op-composite'] if constants else []
            spv = (fg if name == 'edge_snap480' else target) / (name + '.spv')
            subprocess.run([compiler.with_name('spirv-opt'), *specialize, '-O', intermediate, '-o', spv], check=True)
            subprocess.run([compiler.with_name('spirv-val'), '--target-env', 'vulkan1.2', spv], check=True)
            if name == 'warp_mlfi':
                prediction = target / PREDICT
                subprocess.run([compiler.with_name('spirv-opt'), '--set-spec-const-default-value',
                                '0:0 1:0 2:1 3:1 4:1', '--freeze-spec-const', '--fold-spec-const-op-composite',
                                '-O', intermediate, '-o', prediction], check=True)
                subprocess.run([compiler.with_name('spirv-val'), '--target-env', 'vulkan1.2', prediction], check=True)
    shutil.copy2(graph, target / MLFI_MODEL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('ndk', 'vulkan-headers', 'vela-provider', 'qnn-sdk', 'runtime', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--models', type=Path, help='Package 40 SM8850 SR graphs compiled from fsr4.wpack (defaults to runtime/fsr4)')
    parser.add_argument('--mlfi-graph', type=Path, required=True, help='Package 40 HTP v81 MLFI FG2 192x112 graph')
    args = parser.parse_args()
    verify_graph(args.mlfi_graph, MLFI_DIGEST)
    fg = args.out / 'assets/vela/fg'
    # Do not silently package files left by a previous multi-model build.
    allowed = {fg / 'mlfi' / MLFI_MODEL, fg / 'mlfi' / PREDICT, fg / 'activity.spv', fg / 'activity_detail.spv', fg / 'edge_snap480.spv'}
    allowed.update(fg / 'mlfi' / (name + '.spv') for name in FG_SHADERS if name != 'edge_snap480')
    if any(p.is_file() and p not in allowed for p in fg.rglob('*')):
        parser.error('Unexpected frame generation assets. Use a fresh --out directory for MLFI FG2.')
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
    for name, digest in SR_MODELS.items():
        verify_graph(models / name, digest)
        shutil.copy2(models / name, payload)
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
    stage_framegen(args.vela_provider.parent, args.mlfi_graph, fg, glslc)
    subprocess.run([glslc, '--target-env=vulkan1.2', '-O', SOURCE / 'tensor_tile.comp',
                    '-o', payload / 'tensor_tile.spv'], check=True)


if __name__ == '__main__':
    main()
