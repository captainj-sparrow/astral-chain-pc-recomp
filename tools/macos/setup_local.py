"""Build a player's installation from the public launcher's read-only kit."""
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

KIT = Path(__file__).resolve().parent
VERSION = (KIT / 'kit-id').read_text().strip()


def install(root, inputs):
    root.mkdir(mode=0o700, exist_ok=True)
    owner = root / '.astral-launcher'
    if not owner.exists():
        if any(root.iterdir()):
            raise ValueError(f'Choose another destination. {root} already contains files.')
        owner.touch(exist_ok=False)
    with owner.open('r') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build = root / 'build/v101'
        complete = root / '.ready'
        if complete.exists() and complete.read_text() == VERSION and (build / 'astralchain').is_file():
            return
        if len(inputs) != 3 or not all(Path(p).is_file() for p in inputs):
            raise ValueError('Select the base game, update and console keys to install.')
        if subprocess.run(['/usr/bin/xcrun', '--find', 'clang'], stdout=subprocess.DEVNULL).returncode:
            raise ValueError('Install Apple’s Command Line Tools using xcode-select --install, then reopen the launcher.')
        complete.unlink(missing_ok=True)
        shutil.copytree(KIT / "source", root, symlinks=True, dirs_exist_ok=True)
        build.mkdir(parents=True, exist_ok=True)
        for item in (KIT / 'lib').iterdir():
            shutil.copy2(item, build / item.name)
        link_dir = root / 'deps/lib'
        link_dir.mkdir(exist_ok=True)
        for name, binary in json.loads((root / 'deps/link-names.json').read_text()).items():
            link = link_dir / name
            if link.is_symlink():
                link.unlink()
            link.symlink_to(build / binary)
        os.chdir(root)
        env = dict(os.environ, HOMEBREW_PREFIX='deps', PATH='/usr/bin:/bin:/usr/sbin:/sbin',
                   VK_DRIVER_FILES=str(build / 'MoltenVK_icd.json'), PYTHONNOUSERSITE='1', PYTHONDONTWRITEBYTECODE='1')
        steps = [
            ('Verifying and extracting your game', ['tools/extract.py', '--base', inputs[0], '--update', inputs[1],
                                                    '--keys', inputs[2], '--work', 'build']),
            ('Lifting your game code', ['recomp/gen.py', '--exefs', 'build/extracted/v101/exefs', '--out',
                                        'generated/v101', '--patches', 'recomp/patches-v101.txt', '--version', 'v101']),
            ('Compiling the native game', ['tools/build_game.py', '--version', 'v101']),
            ('Preparing your shaders', ['tools/prepare_shaders.py', 'build/v101']),
            ('Packing the local shader cache', ['tools/pack_shader_cache.py', 'build/v101/shader-cache']),
        ]
        with (root / 'setup.log').open('w') as log:
            for label, args in steps:
                print(label, flush=True)
                print(label, file=log, flush=True)
                subprocess.run([sys.executable, '-E', '-s', '-B', *args], env=env, stdout=log,
                               stderr=subprocess.STDOUT, check=True)
        tmp = complete.with_suffix('.tmp')
        tmp.write_text(VERSION)
        tmp.replace(complete)


if __name__ == '__main__':
    try:
        install(Path(sys.argv[1]).resolve(), sys.argv[2:])
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(f'Setup could not finish: {exc}')
