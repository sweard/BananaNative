"""Build the optional X9U test package's Android HTP bridge and model stage."""
import argparse
import hashlib
from pathlib import Path
import re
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
    'qcom_bm_luma': ('951a216e8722afe244a80cbbda2b4dec1118add6db91bae74df7c0cf1858512a', ''),
    'qcom_bm_motion': ('920736f97c9fdd5c510e00463e40de75b10ca0df5a683e5f6b1c34d428697fbb', ''),
    'pack_mlfi_qrgb': ('c9a71f41ee66ba451316e4974b6d489d7786350563411aeb70736d610d6e6e52', '0:0'),
    'pack_mlfi_fused': ('bc6d95de60e2cfa430304b10349b2eafd51985cdf1cef8e315b8cde4dfbe5b05', '0:0'),
    'decode_mlfi_s1': ('3889c15aa396eb2e4bf46107218e554232a552a5bdd35e39c3bb8a2c77cfeeae', '0:0 1:0'),
    'decode_mlfi_s3': ('ef4b14eedef5dc8489a3340eebf5e72243093334af0dcde93d7c3c914e278a9a', ''),
    'pan_est': ('1ec8e0aac5494087a95fa6984c0a7d534001c7fa0f29dcb87d7d1a02206b3561', ''),
    'edge_snap480': ('5f7189fc500f2eee6ed4011c614d1903a56718ecab8bf57b14e5891b730a5a90', ''),
    'warp_mlfi': ('2ed49f00d190b8f14d5349ab322f8148b42448a912951ab3ebd7cb8d59d3ef95', '0:0 1:0 2:1 3:1'),
}


# The 2x midpoint module freezes SPEC_IS_3X off. Instant uses the same
# verified source with arbitrary-time warp enabled for t=1.5.
def variants(name, constants):
    if name == 'pan_est':
        for stage in range(8):
            yield f'pan_est_{stage}.spv', [f'-DPAN_ONLY_MODE={stage}'], ''
    elif name == 'edge_snap480':
        for stage in (1, 2):
            yield f'edge_snap480_{stage}.spv', [f'-DES_PASS={stage}'], ''
    elif name == 'warp_mlfi':
        for output, predict in (('warp_mlfi', 0), ('warp_predict', 1)):
            # No GameMV / RIFE or external occlusion buffer. Edge Snap consumes pan estimates.
            spec = f'{constants} 4:{predict} 6:0 7:0 8:{predict} 9:{predict} 10:0 11:0 12:0 13:1'
            yield f'{output}.spv', [], spec
            # Hardware motion supplies an RG8 occlusion map at binding 5.
            hardware = spec.replace('11:0', '11:1')
            yield f'{output}_bm.spv', [], hardware
            if predict:
                yield 'warp_gffe.spv', ['-DWARP_GFFE_HIST=1'], spec
                yield 'warp_gffe_bm.spv', ['-DWARP_GFFE_HIST=1'], hardware
    else:
        yield name + '.spv', [], constants


def check_fg_module(compiler, spv, name):
    subprocess.run([compiler.with_name('spirv-val'), '--target-env', 'vulkan1.2', spv], check=True)
    # A valid desktop module can still use unbound descriptors on Android.
    # Verify the specialized interface against FgPass before packaging.
    code = subprocess.check_output([compiler.with_name('spirv-dis'), spv], text=True)
    bindings = {int(n) for n in re.findall(r'OpDecorate %\S+ Binding (\d+)', code)}
    group = '128 1 1' if name == 'pan_est' else '16 16 1' if name == 'decode_mlfi_s1' else '16 8 1'
    if f'LocalSize {group}' not in code or ' SpecId ' in code:
        raise ValueError(f'Unexpected FG workgroup or unfrozen specialization: {spv.name}')
    if name == 'pan_est':
        valid = 3 in bindings and bindings <= {0, 1, 2, 3}
    elif name == 'warp_mlfi':
        expected = {0, 1, 2, 3, 4, 6, 7}
        if spv.name.endswith('_bm.spv'):
            expected.add(5)
        if spv.name.startswith('warp_gffe'):
            expected.update((14, 15))  # Earlier color and flow. No depth in the window path.
        valid = bindings == expected
    elif name.startswith('qcom_bm_'):
        valid = bindings == set(range(7))
        if name == 'qcom_bm_motion':
            valid &= 'OpImageBlockMatchSADQCOM' in code and code.count('BlockMatchTextureQCOM') == 2
    else:
        count = {'decode_mlfi_s1': 5, 'decode_mlfi_s3': 2, 'edge_snap480': 6}.get(name, 3)
        valid = bindings == set(range(count))
    if not valid:
        raise ValueError(f'Unexpected FG bindings for {spv.name}: {sorted(bindings)}')


def stage_framegen(source, graph, fg, compiler, spirv_tools=None):
    """Stage Vela v0.35.0 SDR 2x interpolation for MLFI FG2 and Fast Hardware."""
    target = fg / 'mlfi'
    target.mkdir(parents=True, exist_ok=True)
    for name, flags in [('activity.spv', []), ('activity_detail.spv', ['-DFG_DETAIL'])]:
        activity = fg / name
        subprocess.run([compiler, '--target-env=vulkan1.2', '-O', *flags, SOURCE / 'fg_activity.comp', '-o', activity], check=True)
        check_fg_module(compiler, activity, 'activity')
    with tempfile.TemporaryDirectory() as tmp:
        intermediate = Path(tmp) / 'shader.spv'
        for name, (digest, constants) in FG_SHADERS.items():
            src = source / 'npu-layer/npufg/shaders' / (name + '.comp')
            if hashlib.sha256(src.read_bytes()).hexdigest() != digest:
                raise ValueError(f'Unexpected Vela v0.35.0 shader: {name}')
            motion = name == 'qcom_bm_motion'
            if name == 'warp_mlfi' or motion:
                local = Path(tmp) / src.name
                local.write_text(src.read_text())
                patch = 'block_match.patch' if motion else 'warp.patch'
                subprocess.run(['git', 'apply', '-C1', SOURCE / patch], cwd=tmp, check=True)
                src = local
            # The NDK's bundled 2022 optimizer predates SPV_QCOM_image_processing.
            tools = compiler
            if motion:
                external = shutil.which('spirv-opt')
                tools = spirv_tools / 'spirv-opt' if spirv_tools else Path(external) if external else compiler
            for filename, flags, spec in variants(name, constants):
                subprocess.run([compiler, '--target-env=vulkan1.2', '-O0' if motion else '-O', *flags, src, '-o', intermediate], check=True)
                specialize = ['--set-spec-const-default-value', spec, '--freeze-spec-const', '--fold-spec-const-op-composite'] if spec else []
                spv = target / filename
                subprocess.run([tools.with_name('spirv-opt'), *specialize, '-O', intermediate, '-o', spv], check=True)
                check_fg_module(tools, spv, name)
    shutil.copy2(graph, target / MLFI_MODEL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('ndk', 'vulkan-headers', 'vela-provider', 'qnn-sdk', 'runtime', 'out'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--models', type=Path, help='Package 40 SM8850 SR graphs compiled from fsr4.wpack (defaults to runtime/fsr4)')
    parser.add_argument('--mlfi-graph', type=Path, required=True, help='Package 40 HTP v81 MLFI FG2 192x112 graph')
    parser.add_argument('--spirv-tools', type=Path, help='SPIRV-Tools bin directory with SPV_QCOM_image_processing support (defaults to PATH)')
    args = parser.parse_args()
    verify_graph(args.mlfi_graph, MLFI_DIGEST)
    fg = args.out / 'assets/vela/fg'
    # Do not silently package files left by a previous multi-model build.
    allowed = {fg / 'mlfi' / MLFI_MODEL, fg / 'activity.spv', fg / 'activity_detail.spv'}
    allowed.update(fg / 'mlfi' / filename for name, (_, spec) in FG_SHADERS.items()
                   for filename, _, _ in variants(name, spec))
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
        # The project's Vulkan headers provide core and video definitions only.
        # Avoid picking the NDK's older umbrella header and its sibling core.
        if not (args.vulkan_headers / 'include/vulkan/vulkan.h').exists():
            (work / 'vulkan').mkdir()
            (work / 'vulkan/vulkan.h').write_text('#include <vulkan/vulkan_core.h>\n')
        cxx = next((args.ndk / 'toolchains/llvm/prebuilt').glob('*/bin/aarch64-linux-android33-clang++'))
        lib = args.out / 'jniLibs/arm64-v8a'
        lib.mkdir(exist_ok=True, parents=True)
        subprocess.run([cxx, '-std=c++20', '-O2', '-Wno-missing-field-initializers', '-fPIC',
                        '-shared', '-fvisibility=hidden', '-static-libstdc++', '-Wl,-z,max-page-size=16384',
                        '-Wl,--no-undefined', '-I', work, '-I', args.vulkan_headers / 'include',
                        '-I', args.qnn_sdk / 'include/QNN', SOURCE / 'bridge.cpp', '-ldl', '-llog', '-landroid',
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
    stage_framegen(args.vela_provider.parent, args.mlfi_graph, fg, glslc, args.spirv_tools)
    subprocess.run([glslc, '--target-env=vulkan1.2', '-O', SOURCE / 'tensor_tile.comp',
                    '-o', payload / 'tensor_tile.spv'], check=True)


if __name__ == '__main__':
    main()
