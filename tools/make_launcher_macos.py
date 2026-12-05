"""Build the public macOS launcher from port source and generic build tools.

Run from the packaging checkout with --tools-root pointing at the prepared developer checkout.
Supply a new output .app path. The disk image is created from this app alone.
"""
import argparse
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile

from check_content import problems_for
from package_macos import bundle_libraries, minimum_macos

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ('extract', 'build_game', 'hostmem', 'romfs_index', 'build_shaders', 'check_content',
           'ffx_sdk', 'ui_text_catalogs', 'prepare_shaders', 'pack_shader_cache', 'shader_census')
FORMULAS = {'sdl3': ('SDL3', 'SDL3'), 'vulkan-loader': ('vulkan', None), 'opus': ('opus', 'opus'),
            'libvpx': ('vpx', 'vpx'), 'zstd': ('zstd', None)}


def copy(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def sign_resources(resources, signing_args):
    # Dependencies are ordinary Mach-O files here, including Python extension modules.
    magics = {bytes.fromhex(value) for value in (
        'feedface', 'cefaedfe', 'feedfacf', 'cffaedfe',
        'cafebabe', 'bebafeca', 'cafebabf', 'bfbafeca')}
    for path in sorted(resources.rglob('*')):
        if path.is_symlink() or not path.is_file():
            continue
        with path.open('rb') as stream:
            if stream.read(4) not in magics:
                continue
        subprocess.run(['codesign', *signing_args, path], check=True)


def build(app, dev, identity=None):
    resources = app / 'Contents/Resources'
    source = resources / 'source'
    # Only version-controlled runtime, lifter and catalog sources. No working-tree build products.
    paths = subprocess.check_output(['git', '-C', ROOT, 'ls-files', '-z', '--', 'runtime', 'recomp', 'lang']).decode()
    for name in paths.split('\0'):
        if name and not name.startswith('runtime/third_party/ffx-vk-linux/') and not name.endswith(('.ico', '.rc', '.manifest')):
            copy(ROOT / name, source / name)
    for tool in SCRIPTS:
        copy(ROOT / 'tools' / (tool + '.py'), source / 'tools' / (tool + '.py'))
    for tag in ('1.0.0', '1.0.1'):
        name = f'tools/data/expected-v{tag}.json'
        copy(ROOT / name, source / name)
    for name in ('VERSION', 'LICENSE', 'THIRD_PARTY_NOTICES.md'):
        copy(ROOT / name, source / name)
    copy(ROOT / 'tools/macos/setup_local.py', resources / 'setup_local.py')

    # The only renderer build headers taken from the local SDK build are AMD's two FSR headers.
    sdk_headers = {'fsr3_spv.h': '8f0201415bd0584c705448e52df1b96074d57b784317161ef0195392de681703',
                   'ffxfg_spv.h': '2044b4f0fbdb0abeb4937640087bc9ffb9c9ffd917c4735fc4fa7dc48b89eade'}
    for name, expected_hash in sdk_headers.items():
        header = dev / 'build/v101' / name
        if hashlib.sha256(header.read_bytes()).hexdigest() != expected_hash:
            raise ValueError(f'Unexpected FidelityFX header: {name}')
        copy(header, source / 'build/v101' / name)
    headers = source / 'deps/include'
    copy(dev / 'toolchain/vma/vk_mem_alloc.h', headers / 'vk_mem_alloc.h')
    brew = Path(subprocess.check_output(['brew', '--prefix'], text=True).strip()) / 'opt'
    for name in ('vulkan', 'vk_video'):
        shutil.copytree(brew / 'vulkan-headers/include' / name, headers / name)
    libs = resources / 'lib'
    libs.mkdir()
    extra = []
    link_names = {}
    for formula, (lib, header) in FORMULAS.items():
        # Use the major-version install name expected by the loader, not Homebrew's formula symlink.
        path = brew / formula / 'lib' / f'lib{lib}.dylib'
        install_name = subprocess.check_output(['otool', '-D', path], text=True).splitlines()[1]
        original = Path(install_name)
        extra.append(original)
        if header:
            shutil.copytree(brew / formula / 'include' / header, headers / header)
        link_names[path.name] = original.name
    (source / 'deps/link-names.json').write_text(json.dumps(link_names))
    for name in ('zstd.h', 'zdict.h', 'zstd_errors.h'):
        copy(brew / 'zstd/include' / name, headers / name)
    for name in ('ac_xlate', 'ac_xlate.id'):
        copy(dev / 'build/xlate' / name, libs / name)
    manifest = brew / 'molten-vk/etc/vulkan/icd.d/MoltenVK_icd.json'
    icd = json.loads(manifest.read_text())
    driver = manifest.parent / icd['ICD']['library_path']
    dependencies = bundle_libraries(libs, [libs / 'ac_xlate'], driver, *extra)
    icd['ICD']['library_path'] = './' + driver.name
    (libs / manifest.name).write_text(json.dumps(icd))
    copy(brew / 'ninja/bin/ninja', source / 'bin/ninja')
    for name in ('hactool', 'LICENSE'):
        copy(dev / 'toolchain/hactool' / name, source / 'toolchain/hactool' / name)
    for formula in {f.parent.parent for f in dependencies.values()} | {brew / 'ninja', brew / 'vulkan-headers'}:
        for pat in ('LICENSE*', 'COPYING*'):
            for f in formula.glob(pat):
                if f.is_file():
                    copy(f, resources / 'licenses' / (formula.resolve().parent.name + '-' + f.name))

    for notice, name in (
        (ROOT / 'tools/vendor/ryujinx/LICENSE.txt', 'Ryujinx.txt'),
        (dev / 'toolchain/src/hactool/mbedtls/apache-2.0.txt', 'mbedtls.txt'),
        ((dev / 'build').resolve().parent / 'toolchain/ffx-sdk/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55/LICENSE.txt', 'FidelityFX-SDK.txt'),
        (next((dev / 'toolchain/nuget/microsoft.dotnet.ilcompiler').glob('*/THIRD-PARTY-NOTICES.TXT')), 'NativeAOT-notices.txt')
    ):
        copy(notice, resources / 'licenses' / name)

    python = next((dev / 'toolchain/python').glob('cpython-3.12.*-macos-aarch64-none'))
    copy(python / 'bin/python3.12', resources / 'python/bin/python3.12')
    stdlib = resources / 'python/lib/python3.12'
    ignore = shutil.ignore_patterns('__pycache__', '*.pyc', '.DS_Store', 'site-packages', 'tests', 'test', 'idlelib', 'ensurepip')
    shutil.copytree(python / 'lib/python3.12', stdlib, ignore=ignore)
    site = dev / '.venv/lib/python3.12/site-packages'
    for pkg in ('numpy', 'lz4', 'cryptography', 'cffi', 'pycparser', 'zstandard'):
        shutil.copytree(site / pkg, stdlib / 'site-packages' / pkg, ignore=ignore)
        for metadata in site.glob(pkg + '-*.dist-info'):
            shutil.copytree(metadata, stdlib / 'site-packages' / metadata.name)
    for f in site.glob('_cffi_backend.cpython-312-*.so'):
        copy(f, stdlib / 'site-packages' / f.name)
    exe = app / 'Contents/MacOS/AstralChainLauncher'
    exe.parent.mkdir()
    subprocess.run(['clang', '-arch', 'arm64', '-mmacosx-version-min=14.4', '-fobjc-arc',
                    '-Wall', '-Wextra', '-Werror', '-Wno-deprecated-declarations', ROOT / 'tools/macos/public_launcher.m',
                    '-framework', 'AppKit', '-o', exe], check=True)
    signing_args = ['--force', '--sign', identity or '-']
    if identity:
        signing_args.extend(['--options', 'runtime', '--timestamp'])
        sign_resources(resources, signing_args)
    digest = hashlib.sha256()
    for file in sorted(resources.rglob('*')):
        if file.is_file():
            forbidden = {'astralchain', 'romfs.bin', 'romfs-index.bin', 'prod.keys', 'shader-cache.pack'}
            if file.name in forbidden or file.suffix in ('.spv', '.nsp', '.xci') or problems_for(file, allow_large=True):
                raise ValueError(f'Unexpected content in public launcher: {file.relative_to(resources)}')
            digest.update(str(file.relative_to(resources)).encode() + b'\0' + hashlib.sha256(file.read_bytes()).digest())
    (resources / 'kit-id').write_text(digest.hexdigest())
    minimum = max(minimum_macos(f) for f in [exe, *libs.glob('*.dylib'), libs / 'ac_xlate', source / 'bin/ninja'])
    plist = dict(CFBundleName='Astral Chain Launcher', CFBundleIdentifier='org.astralchain.recomp.setup',
                 CFBundleExecutable=exe.name, CFBundlePackageType='APPL', CFBundleVersion='1',
                 CFBundleShortVersionString=(ROOT / 'VERSION').read_text().strip(),
                 LSMinimumSystemVersion='.'.join(map(str, minimum)), NSHighResolutionCapable=True)
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(plist))
    subprocess.run(['codesign', *signing_args, app], check=True)
    subprocess.run(['codesign', '--verify', '--deep', '--strict', app], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tools-root', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--identity', help='Developer ID Application signing identity for distribution')
    args = parser.parse_args()
    out = args.out.resolve()
    if out.suffix != '.app' or out.exists():
        parser.error('--out must be a new .app')
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as td:
        app = Path(td) / out.name
        build(app, args.tools_root.resolve(), args.identity)
        app.rename(out)


if __name__ == '__main__':
    main()
