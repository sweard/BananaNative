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


FUSED_MODEL = 'mlfi_fused_320_w8a8.bin'
RIFE_EXTRA = {
    'ultra_fast': ('rife415_lite_224x128_pyr_gs16_b23.bin', 'af7ba127bdb99ad3cd2c2ef9e8f3d7c4c5aa25534ff78838422f96dce12cb002'),
    'fast': ('rife415_lite_256x160_pyr_gs16_b23.bin', 'da5b904d8c33443b8596ebc9594b8b4ff943274298c7525a459b0da45ea429c7'),
}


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


def stage_framegen(source, graph, target, compiler, model):
    """Stage only the SDR 2x optical-flow path from Vela v0.28.0."""
    # Android uses two-frame interpolation without the optional splat work buffer.
    shaders = {
        'pack_mlfi_qrgb': ('6cb28cff364b3504224b0ffb907c884bc38bab7a9c2162fde8daa2fe4748c378', '0:0'),
        'pack_rife': ('e6b7fd5711f9ba0e534243f29c96587c5d0441184b74e728254c460514454a56', '0:0 1:0'),
        'decode_mlfi_s1': ('a7547017fdeb2fc88f76f76a605c2461318075373ef26920ee6fa6befe4883db', '0:0 1:0'),
        'decode_rife': ('c40dc7154f48a8bc1d317f6d00662497efb5feeade930f63c15bfcbaa6a042df', ''),
        'decode_rife_hires': ('b59427076bd21b68ce5530ad69303b052b584ccca433311954bcc924c87d94d4', ''),
        'edge_snap480': ('69927bd32f676572c4113af353e85d217859c609bbd2fc6aadc24eea3706a5dc', ''),
        'warp_mlfi': ('ac8c3cb5088ae500292272ae6c3f6cd601b55c8d646682e99e2eb6c6020920a9', '0:1 1:0 2:1 3:1 4:0'),
    }
    digest = '860048601760ffb329f37e7cd37c3ee028cdc53fc79796beeb6aa460bb24b071'
    if model != RIFE_MODEL:
        digest = 'c5ef16bf1719abbc97d68aed1193d1693992a159cc9e95f722e98bd30a1d3b3f'
        # The RIFE stage is always built first and supplies the shared edge pass.
        del shaders['pack_rife'], shaders['decode_rife'], shaders['decode_rife_hires'], shaders['edge_snap480']
        shaders.update({
            'pack_mlfi_fused': ('bc6d95de60e2cfa430304b10349b2eafd51985cdf1cef8e315b8cde4dfbe5b05', '0:0'),
            'decode_mlfi_s3': ('ef4b14eedef5dc8489a3340eebf5e72243093334af0dcde93d7c3c914e278a9a', ''),
            'warp_mlfi': (shaders['warp_mlfi'][0], f'0:0 1:0 2:{int(model == MLFI_MODEL)} 3:1 4:0'),
        })
    if model == FUSED_MODEL:
        digest = 'e5405c61769e3b3f818eeeacca2e28f6b37bd094aff45df9a80081984118cc7a'
    verify_graph(graph, digest)
    target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        intermediate = Path(tmp) / 'shader.spv'
        for name, (digest, constants) in shaders.items():
            src = source / 'npu-layer/npufg/shaders' / (name + '.comp')
            if hashlib.sha256(src.read_bytes()).hexdigest() != digest:
                raise ValueError(f'Unexpected Vela v0.28.0 shader: {name}')
            subprocess.run([compiler, '--target-env=vulkan1.2', '-O', src, '-o', intermediate], check=True)
            specialize = ['--set-spec-const-default-value', constants, '--freeze-spec-const', '--fold-spec-const-op-composite'] if constants else []
            spv = (target.parent if name == 'edge_snap480' else target) / (name + '.spv')
            subprocess.run([compiler.with_name('spirv-opt'), *specialize, '-O', intermediate, '-o', spv], check=True)
            subprocess.run([compiler.with_name('spirv-val'), '--target-env', 'vulkan1.2', spv], check=True)
    shutil.copy2(graph, target / model)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('ndk', 'vulkan-headers', 'vela-provider', 'qnn-sdk', 'runtime', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--models', type=Path, help='Package 40 SM8850 SR graphs compiled from fsr4.wpack (defaults to runtime/fsr4)')
    parser.add_argument('--rife-source', type=Path, help='Vela v0.28.0 checkout for optional RIFE 2x')
    parser.add_argument('--rife-graph', type=Path, help='Package 40 HTP v81 RIFE 4.15 Lite 288x160 graph')
    parser.add_argument('--mlfi-graph', type=Path, help='Package 40 HTP v81 MLFI FG2 Fast 192x112 graph')
    parser.add_argument('--mlfi-fused-graph', type=Path, help='Package 40 MLFI Fused 320x180 graph')
    for tier in RIFE_EXTRA:
        parser.add_argument('--rife-' + tier.replace('_', '-') + '-graph', type=Path)
    args = parser.parse_args()
    if args.mlfi_fused_graph and not args.mlfi_graph:
        parser.error('--mlfi-fused-graph requires --mlfi-graph')
    if any(getattr(args, 'rife_' + tier + '_graph') for tier in RIFE_EXTRA) and not args.rife_graph:
        parser.error('Extra RIFE graphs require --rife-graph')
    if args.mlfi_graph and not args.rife_source:
        parser.error('--mlfi-graph requires the v0.28.0 shader source')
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
    for name, digest in SR_MODELS.items():
        verify_graph(models / name, digest)
        shutil.copy2(models / name, payload)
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
        fg.mkdir(exist_ok=True)
        activity = fg / 'activity.spv'
        subprocess.run([glslc, '--target-env=vulkan1.2', '-O', SOURCE / 'fg_activity.comp', '-o', activity], check=True)
        subprocess.run([glslc.with_name('spirv-val'), '--target-env', 'vulkan1.2', activity], check=True)
        stage_framegen(args.rife_source, args.rife_graph, rife, glslc, RIFE_MODEL)
        if args.mlfi_graph:
            stage_framegen(args.rife_source, args.mlfi_graph, fg / 'mlfi', glslc, MLFI_MODEL)
        if args.mlfi_fused_graph:
            stage_framegen(args.rife_source, args.mlfi_fused_graph, fg / 'mlfi_fused', glslc, FUSED_MODEL)
        for tier, (name, digest) in RIFE_EXTRA.items():
            graph = getattr(args, 'rife_' + tier + '_graph')
            if graph:
                verify_graph(graph, digest)
                shutil.copy2(graph, rife / name)
            elif (rife / name).exists():
                parser.error('Use a fresh stage when removing a RIFE model')
        if not args.mlfi_fused_graph and (fg / 'mlfi_fused').exists():
            parser.error('Use a fresh stage when removing MLFI Fused')
    elif rife.exists():
        parser.error('Use a fresh output directory for a stage without RIFE')
    subprocess.run([glslc, '--target-env=vulkan1.2', '-O', SOURCE / 'tensor_tile.comp',
                    '-o', payload / 'tensor_tile.spv'], check=True)


if __name__ == '__main__':
    main()
