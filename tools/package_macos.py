"""Package a locally built game and its extracted data as a personal Apple Silicon app."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

from pack_shader_cache import pack

ROOT = Path(__file__).resolve().parents[1]


def run(*args):
    subprocess.run(args, check=True)


def minimum_macos(binary):
    output = subprocess.check_output(['vtool', '-arch', 'arm64', '-show-build', binary], text=True)
    version = re.search(r'^\s*minos ([\d.]+)$', output, re.MULTILINE)
    if not version:
        raise ValueError(f'{binary}: missing arm64 deployment target')
    return tuple(map(int, version[1].split('.')))


def bundle_libraries(runtime, programs, driver, *libraries):
    """Walk the Mach-O dependencies and point every non-system load at its bundled copy."""
    pending = list(programs)
    copied = {}

    def include(source):
        name = source.name
        if name in copied and copied[name] != source.resolve():
            raise ValueError(f'conflicting libraries named {name}')
        if name not in copied:
            shutil.copy2(source, runtime / name)
            copied[name] = source.resolve()
            pending.append(runtime / name)
        return name

    for source in (driver, *libraries):
        include(source)
    while pending:
        binary = pending.pop()
        listing = subprocess.check_output(['otool', '-arch', 'arm64', '-L', binary], text=True)
        deps = [line.strip().split(' (compatibility version')[0] for line in listing.splitlines()[1:]]
        edits = []
        if binary.suffix == '.dylib':
            edits += ['-id', '@loader_path/' + binary.name]
            deps = deps[1:]  # the dylib's own install name
        for dep in deps:
            if dep.startswith(('/System/Library/', '/usr/lib/')):
                continue
            source = Path(dep)
            if dep.startswith(('@rpath/', '@loader_path/')) and binary.name in copied:
                source = copied[binary.name].parent / dep.split('/', 1)[1]
            if not source.is_absolute() or not source.is_file():
                raise ValueError(f'{binary.name}: unresolved dependency {dep}')
            edits += ['-change', dep, '@loader_path/' + include(source)]
        binary.chmod(0o755)
        if edits:
            run('install_name_tool', *edits, binary)
        run('codesign', '--force', '--sign', '-', binary)
    return copied


def package(app, version, prepared):
    build = ROOT / 'build' / version
    extracted = ROOT / 'build/extracted' / version
    resources = app / 'Contents/Resources'
    runtime = resources / 'runtime'
    macos = app / 'Contents/MacOS'
    runtime.mkdir(parents=True)
    macos.mkdir()
    for name in ('astralchain', 'romfs-index.bin'):
        shutil.copy2(build / name, runtime / name)
    for name in ('ac_xlate', 'ac_xlate.id'):
        shutil.copy2(ROOT / 'build/xlate' / name, runtime / name)
    shutil.copytree(build / 'lang', runtime / 'lang')
    shutil.copytree(extracted / 'exefs', resources / 'exefs')
    fonts = extracted.parent / 'firmware/shared-fonts'
    if fonts.is_dir():
        shutil.copytree(fonts, runtime / 'shared-fonts')
    (resources / 'romfs').mkdir()
    # macOS cp uses filesystem clones where supported and falls back to copying.
    run('/bin/cp', '-c', extracted / 'romfs/romfs.bin', resources / 'romfs/romfs.bin')

    for source in (build, prepared):
        if source is None:
            continue
        for name in ('shader-programs.bin', 'shader-answers.bin', 'pipeline-keys.bin',
                     'pipeline-cache.bin', 'shader-prepared.bin', 'seed-programs.bin', 'seed-answers.bin'):
            if (source / name).is_file():
                shutil.copy2(source / name, runtime / name)
        if (source / 'shader-cache').is_dir():
            shutil.copytree(source / 'shader-cache', runtime / 'shader-cache', dirs_exist_ok=True)
    if (runtime / 'shader-cache').is_dir():
        pack(runtime / 'shader-cache')

    prefix = Path(subprocess.check_output(['brew', '--prefix', 'molten-vk'], text=True).strip())
    manifest = prefix / 'etc/vulkan/icd.d/MoltenVK_icd.json'
    icd = json.loads(manifest.read_text())
    driver = manifest.parent / icd['ICD']['library_path']
    libraries = bundle_libraries(runtime, [runtime / 'astralchain', runtime / 'ac_xlate'], driver)
    icd['ICD']['library_path'] = './' + driver.name
    (runtime / manifest.name).write_text(json.dumps(icd, indent=2) + '\n')
    licenses = resources / 'Licenses'
    licenses.mkdir()
    for name in ('LICENSE', 'THIRD_PARTY_NOTICES.md'):
        shutil.copy2(ROOT / name, licenses / name)
    for library in set(libraries.values()):
        formula = library.parent.parent
        for pattern in ('LICENSE*', 'COPYING*'):
            for notice in formula.glob(pattern):
                if notice.is_file():
                    shutil.copy2(notice, licenses / f'{formula.parent.name}-{notice.name}')

    run('clang', '-arch', 'arm64', '-mmacosx-version-min=14.4', '-fobjc-arc', '-Wall', '-Wextra', '-Werror',
        ROOT / 'tools/macos/launcher.m', '-framework', 'AppKit', '-o', macos / 'AstralChain')
    run('sips', '-s', 'format', 'icns', ROOT / 'runtime/astralchain.ico', '--out', resources / 'Game.icns')
    digest = hashlib.sha256()
    for item in sorted(runtime.rglob('*')):
        if item.is_file():
            digest.update(os.fsencode(item.relative_to(runtime)) + b'\0')
            digest.update(hashlib.sha256(item.read_bytes()).digest())
    release = (ROOT / 'VERSION').read_text().strip()
    binaries = [runtime / 'astralchain', runtime / 'ac_xlate', macos / 'AstralChain', *runtime.glob('*.dylib')]
    minimum = '.'.join(map(str, max(map(minimum_macos, binaries))))
    plist = dict(CFBundleName='Astral Chain', CFBundleIdentifier='org.astralchain.recomp.personal',
                 CFBundlePackageType='APPL', CFBundleExecutable='AstralChain', CFBundleIconFile='Game.icns',
                 CFBundleShortVersionString=release, CFBundleVersion=release, LSMinimumSystemVersion=minimum,
                 ACRuntimeID=f'{version}-{digest.hexdigest()[:16]}',
                 NSHighResolutionCapable=True, LSApplicationCategoryType='public.app-category.games')
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(plist))
    run('codesign', '--force', '--sign', '-', app)
    run('codesign', '--verify', '--deep', '--strict', app)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--version', choices=('v100', 'v101'), default='v101')
    ap.add_argument('--prepared', type=Path, help='prepared shader build directory for the same game and translator')
    ap.add_argument('--out', type=Path, default=ROOT / 'build/macos/Astral Chain.app')
    args = ap.parse_args()
    out = args.out.resolve()
    if sys.platform != 'darwin' or out.suffix != '.app' or out.exists():
        ap.error('use macOS and a new .app output path')
    if args.prepared and not (args.prepared / 'shader-prepared.bin').is_file():
        ap.error('prepared directory is missing shader-prepared.bin')
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        app = Path(tmp) / out.name
        package(app, args.version, args.prepared)
        app.rename(out)
    print(out)


if __name__ == '__main__':
    main()
