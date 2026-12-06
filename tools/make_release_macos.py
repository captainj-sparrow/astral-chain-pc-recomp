"""Build the public macOS launcher, Astral Chain Launcher.app, and its disk image from pinned inputs.

    python3 tools/make_release_macos.py --out build/release-macos [--identity "Developer ID Application: ..."]

The model of docs/macos.md ("Public launcher disk image"): the image carries the setup, the port's sources and the
libraries the game links, never game code or data; the player's Mac verifies and extracts their own files, lifts and
compiles the game with Apple's Command Line Tools and prepares its shaders (tools/macos/setup_local.py).

Every input is pinned, so a GitHub Actions runner (.github/workflows/macos-launcher.yml) and a developer Mac build the
same kit from the same commit:

    PINS        downloads checked against their SHA-256: python-build-standalone, the sources of SDL3, Opus, libvpx,
                zstd, Vulkan-Headers and the Vulkan loader (built here for arm64 with MACOSX_DEPLOYMENT_TARGET), the
                MoltenVK release dylib (thinned to arm64), ninja and the licence texts of what has none in its archive
    PyPI        tools/requirements-installer.txt, binary wheels only, into the bundled Python
    translator  tools/build_xlate.py (the .NET 10 SDK)
    hactool     tools/build_hactool.py (pinned commit and patches)
    FSR 3       tools/ffx_sdk.py's pinned AMD sources, compiled with glslc into fsr3_spv.h and ffxfg_spv.h

The host needs the Xcode Command Line Tools, git, cmake, Microsoft's .NET 10 SDK (not Homebrew's), and glslc, spirv-dis and spirv-val on PATH
(Homebrew's shaderc and spirv-tools). Nothing of Homebrew goes into the image. Downloads and builds are kept under
--work (default build/macos-release-work), so a second run rebuilds only the app.

The output directory gets the .app, the .dmg, SHA256SUMS and manifest.json (every pin, tool version and file hash of
the kit). With --identity everything is signed with the hardened runtime and a timestamp, ready for
tools/macos/notarize.sh; without it the kit is ad-hoc signed and Gatekeeper asks players to approve it.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_content import problems_for  # noqa: E402
import ffx_sdk  # noqa: E402
from package_macos import bundle_libraries, minimum_macos  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
DEPLOYMENT_TARGET = '14.4'   # os_sync_wait_on_address (runtime/platform/macos.c), as tools/build_game.py compiles for
APP_NAME = 'Astral Chain Launcher'
PYTHON = 'python3.14'
GH = 'https://github.com'
# name: (url, sha256, file name in the download cache)
PINS = {
    'python': (f'{GH}/astral-sh/python-build-standalone/releases/download/20261026/'
               'cpython-3.14.10%2B20261026-aarch64-apple-darwin-install_only.tar.gz',
               '30a18bcb9ab75e485b4bf4e5d783dde165571e7e42c56dff47a2d2c5345183a4', 'cpython-3.14.10-macos-arm64.tar.gz'),
    'sdl3': (f'{GH}/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz',
             '60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427', 'SDL3-3.4.22.tar.gz'),
    'opus': ('https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz',
             '6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1', 'opus-1.6.1.tar.gz'),
    'libvpx': (f'{GH}/webmproject/libvpx/archive/refs/tags/v1.17.0.tar.gz',
               '1020f184046187baa2985dbde38e0691f49c44088bca7a1842b0236c6081dc0a', 'libvpx-1.17.0.tar.gz'),
    'zstd': (f'{GH}/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz',
             'eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3', 'zstd-1.5.7.tar.gz'),
    'vulkan-headers': (f'{GH}/KhronosGroup/Vulkan-Headers/archive/refs/tags/v1.4.363.tar.gz',
                       'cbaf687d3c59b9666fe080e7f8396b6b4f4d344a768ee6b337c59852f4526b68', 'Vulkan-Headers-1.4.363.tar.gz'),
    'vulkan-loader': (f'{GH}/KhronosGroup/Vulkan-Loader/archive/refs/tags/v1.4.363.tar.gz',
                      'cc520304a4d8de9a6a1699553d6090aef0c25f87ef6cbc16b7c84ebd99093264', 'Vulkan-Loader-1.4.363.tar.gz'),
    'moltenvk': (f'{GH}/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-macos.tar',
                 'f95765a6229cb7b915990a2890ce12ebe36a730b021545d3d52ae69ce4c4024e', 'MoltenVK-1.4.2-macos.tar'),
    'ninja': (f'{GH}/ninja-build/ninja/releases/download/v1.13.2/ninja-mac.zip',
              'c99048673aa765960a99cf10c6ddb9f1fad506099ff0a0e137ad8960a88f321b', 'ninja-1.13.2-mac.zip'),
    'vma': ('https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/v3.4.0/include/'
            'vk_mem_alloc.h', '8487b7995ad3b263eb73bc5b9a77d71aa69b6bef5d58a715c02d2663afd81f1a',
            'vk_mem_alloc-3.4.0.h'),   # tools/build_game.py VMA_FETCH
    'ninja-license': ('https://raw.githubusercontent.com/ninja-build/ninja/v1.13.2/COPYING',
                      'eb7e9ab9690124c5c9f42bdc81383d886a3dede26345b6ed15bbad7caf81f7ea', 'ninja-1.13.2-COPYING'),
    # tools/build_xlate.py applies MacNativeGames' translator patches; tools/fetch_refs.sh pins this commit
    'mng-license': ('https://raw.githubusercontent.com/ly05010419/MacNativeGames/'
                    'b75be8cfa704df3701e86130c8ced268e79d6b11/LICENSE',
                    'a035ee21f927d2247f30bedc8964c95b3a4d794f76c78cad178b68731815a79a', 'MacNativeGames-LICENSE'),
}
# The libraries the game links (tools/build_game.py LINK_LIBS on macOS): -l name and the include directory it needs
LIBS = {'SDL3': 'SDL3', 'vulkan': None, 'opus': 'opus', 'vpx': 'vpx', 'zstd': None}
# The tools/ scripts setup_local.py runs, and what they import
SCRIPTS = ('extract', 'build_game', 'hostmem', 'romfs_index', 'build_shaders', 'check_content', 'ffx_sdk',
           'ui_text_catalogs', 'prepare_shaders', 'pack_shader_cache', 'shader_census')
STDLIB_SKIP = shutil.ignore_patterns('__pycache__', '*.pyc', '.DS_Store', 'test', 'tests', 'idlelib', 'tkinter',
                                     'turtledemo', 'ensurepip', 'pip', 'pip-*.dist-info', '_tkinter*', 'config-3*')
# The .NET SDK the translator builds with; a newer SDK on the host (GitHub's runners carry one) is not used
DOTNET_SDK = '10.0.404'
MACHO = {bytes.fromhex(m) for m in ('feedface', 'cefaedfe', 'feedfacf', 'cffaedfe', 'cafebabe', 'bebafeca')}


def run(cmd, **kw):
    print('+', ' '.join(str(c) for c in cmd), flush=True)
    return subprocess.run([str(c) for c in cmd], check=True, **kw)


def output(*cmd):
    return subprocess.run([str(c) for c in cmd], check=True, capture_output=True, text=True).stdout.strip()


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def copy(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


class Work:
    def __init__(self, root):
        self.root = root
        self.dl = root / 'dl'
        self.src = root / 'src'
        self.prefix = root / 'prefix'

    def fetch(self, name):
        """The pinned download, from the cache or the network, checked against its sha256."""
        url, want, file = PINS[name]
        path = self.dl / file
        if path.is_file() and sha256_file(path) == want:
            return path
        self.dl.mkdir(parents=True, exist_ok=True)
        part = path.with_name(file + '.part')
        print(f'download {url}', flush=True)
        with urllib.request.urlopen(url, timeout=120) as r, open(part, 'wb') as f:
            shutil.copyfileobj(r, f)
        got = sha256_file(part)
        if got != want:
            part.unlink()
            sys.exit(f'{url}: sha256 {got}, pinned {want}')
        part.replace(path)
        return path

    def unpack(self, name):
        """The pinned archive extracted once into src/<name>; returns its single top-level directory."""
        dest = self.src / name
        stamp = dest / '.unpacked'
        if not stamp.is_file():
            shutil.rmtree(dest, ignore_errors=True)
            dest.mkdir(parents=True)
            path = self.fetch(name)
            if path.suffix == '.zip':
                with zipfile.ZipFile(path) as z:
                    z.extractall(dest)
            else:
                with tarfile.open(path) as t:
                    t.extractall(dest, filter='tar')   # 'tar' keeps the symlinks of the Python and MoltenVK trees
            stamp.write_text('')
        tops = [p for p in dest.iterdir() if p.name != '.unpacked']
        return tops[0] if len(tops) == 1 and tops[0].is_dir() else dest


def build_env(work):
    """A build environment of the system's tools and the requested deployment target. Homebrew's bin may be on PATH
    for cmake, dotnet and glslc; its libraries are kept out of the builds (build_deps) and checked for afterwards."""
    keep = ('HOME', 'TMPDIR', 'USER', 'LANG', 'DEVELOPER_DIR', 'DOTNET_ROOT')
    env = {k: v for k, v in os.environ.items() if k in keep}
    # NativeAOT's link breaks on a package path with spaces, so not under --work by default
    env['NUGET_PACKAGES'] = os.environ.get('NUGET_PACKAGES') or str(Path.home() / '.nuget/packages')
    env['PKG_CONFIG_LIBDIR'] = str(work.prefix / 'lib/pkgconfig')   # only what build_deps installed
    env['DOTNET_CLI_TELEMETRY_OPTOUT'] = '1'
    # dotnet first: a Homebrew bin directory holding cmake or glslc may also hold Homebrew's own dotnet
    tools = [Path(shutil.which(t)).parent for t in ('dotnet', 'cmake', 'git', 'glslc', 'spirv-dis', 'spirv-val')
             if shutil.which(t)]
    env['PATH'] = os.pathsep.join(dict.fromkeys([*map(str, tools), '/usr/bin', '/bin', '/usr/sbin', '/sbin']))
    env['MACOSX_DEPLOYMENT_TARGET'] = DEPLOYMENT_TARGET
    return env


def build_deps(work, env):
    """SDL3, the Vulkan loader and headers, Opus, libvpx and zstd into work.prefix (once), and the MoltenVK driver."""
    prefix = work.prefix
    stamp = prefix / '.built'
    recipe = hashlib.sha256(json.dumps([PINS, DEPLOYMENT_TARGET]).encode()).hexdigest()
    if stamp.is_file() and stamp.read_text() == recipe:
        return
    shutil.rmtree(prefix, ignore_errors=True)
    ninja = work.unpack('ninja') / 'ninja'
    ninja.chmod(0o755)
    common = ['-G', 'Ninja', f'-DCMAKE_MAKE_PROGRAM={ninja}', '-DCMAKE_BUILD_TYPE=Release',
              f'-DCMAKE_INSTALL_PREFIX={prefix}', f'-DCMAKE_PREFIX_PATH={prefix}', '-DCMAKE_OSX_ARCHITECTURES=arm64',
              f'-DCMAKE_OSX_DEPLOYMENT_TARGET={DEPLOYMENT_TARGET}', '-DCMAKE_INSTALL_NAME_DIR=@rpath',
              '-DCMAKE_INSTALL_LIBDIR=lib', '-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local;/opt/local']

    def cmake(name, *options, subdir='.'):
        src = work.unpack(name) / subdir
        build = work.root / 'cmake' / name
        shutil.rmtree(build, ignore_errors=True)
        run(['cmake', '-S', src, '-B', build, *common, *options], env=env)
        run(['cmake', '--build', build, '--parallel'], env=env)
        run(['cmake', '--install', build], env=env)

    cmake('vulkan-headers')
    cmake('vulkan-loader', '-DBUILD_TESTS=OFF', '-DBUILD_WSI_XCB_SUPPORT=OFF', '-DBUILD_WSI_XLIB_SUPPORT=OFF')
    cmake('sdl3', '-DSDL_SHARED=ON', '-DSDL_STATIC=OFF', '-DSDL_TEST_LIBRARY=OFF', '-DSDL_TESTS=OFF',
          '-DSDL_EXAMPLES=OFF', '-DSDL_INSTALL_DOCS=OFF')
    cmake('opus', '-DBUILD_SHARED_LIBS=ON', '-DOPUS_BUILD_PROGRAMS=OFF', '-DOPUS_BUILD_TESTING=OFF')
    cmake('zstd', '-DZSTD_BUILD_SHARED=ON', '-DZSTD_BUILD_STATIC=OFF', '-DZSTD_BUILD_PROGRAMS=OFF',
          '-DZSTD_BUILD_TESTS=OFF', '-DZSTD_LEGACY_SUPPORT=OFF', subdir='build/cmake')
    # libvpx has its own configure; arm64-darwin20-gcc is its Apple Silicon target (NEON, no x86 assemblers)
    # Its makefiles break on paths with spaces, so it builds and installs in a temporary directory.
    flags = f'-arch arm64 -mmacosx-version-min={DEPLOYMENT_TARGET}'
    vpx_env = dict(env, CFLAGS=flags, CXXFLAGS=flags, LDFLAGS=flags)
    with tempfile.TemporaryDirectory(prefix='ac-libvpx-') as td:
        vpx, staged = Path(td) / 'src', Path(td) / 'out'
        shutil.copytree(work.unpack('libvpx'), vpx, symlinks=True)
        run(['./configure', f'--prefix={staged}', '--target=arm64-darwin20-gcc', '--enable-shared',
             '--disable-static', '--disable-examples', '--disable-tools', '--disable-docs', '--disable-unit-tests',
             '--enable-vp8', '--enable-vp9', '--enable-pic'], cwd=vpx, env=vpx_env)
        run(['make', f'-j{os.cpu_count() or 4}'], cwd=vpx, env=vpx_env)
        run(['make', 'install'], cwd=vpx, env=vpx_env)
        shutil.copytree(staged / 'include/vpx', prefix / 'include/vpx')
        for lib in (staged / 'lib').glob('libvpx*.dylib'):
            shutil.copy2(lib, prefix / 'lib' / lib.name, follow_symlinks=False)
    real = (prefix / 'lib/libvpx.dylib').resolve()
    install_name = output('otool', '-D', real).splitlines()[1]
    run(['install_name_tool', '-id', '@rpath/' + Path(install_name).name, real])
    run(['codesign', '--force', '--sign', '-', real])

    for lib in sorted((prefix / 'lib').glob('*.dylib')):
        if lib.is_symlink():
            continue
        deps = output('otool', '-L', lib).splitlines()[1:]
        foreign = [d.strip() for d in deps if not d.strip().startswith(('/usr/lib/', '/System/', '@rpath/', str(prefix)))]
        if foreign:
            sys.exit(f'{lib.name} links outside the pinned builds and the system: {foreign}')
    mvk = work.unpack('moltenvk') / 'MoltenVK' / 'dynamic' / 'dylib' / 'macOS'
    driver = prefix / 'moltenvk' / 'libMoltenVK.dylib'
    driver.parent.mkdir(parents=True)
    run(['lipo', mvk / 'libMoltenVK.dylib', '-thin', 'arm64', '-output', driver])
    copy(mvk / 'MoltenVK_icd.json', driver.parent / 'MoltenVK_icd.json')
    stamp.write_text(recipe)


def dotnet_dir(work):
    """A directory whose global.json pins DOTNET_SDK's feature band: dotnet run there uses that SDK or fails."""
    d = work.root / 'dotnet-sdk'
    d.mkdir(parents=True, exist_ok=True)
    (d / 'global.json').write_text(json.dumps({'sdk': {'version': DOTNET_SDK, 'rollForward': 'latestPatch'}}) + '\n')
    return d


def build_tools(work, env):
    """The shader translator, hactool and the FSR 3 headers, each into work.root (the build scripts skip what is
    current)."""
    xlate = work.root / 'xlate'
    if not (xlate / 'ac_xlate').is_file():
        run([sys.executable, ROOT / 'tools/build_xlate.py', '--out', xlate], env=env, cwd=dotnet_dir(work))
    # A source-built .NET (Homebrew's: nonportable.txt in its NativeAOT pack) links the host's OpenSSL and Brotli.
    foreign = [d.strip() for d in output('otool', '-L', xlate / 'ac_xlate').splitlines()[1:]
               if not d.strip().startswith(('/usr/lib/', '/System/'))]
    if foreign:
        (xlate / 'ac_xlate').unlink()
        sys.exit(f'ac_xlate links libraries outside macOS: {foreign}. Build it with Microsoft\'s .NET SDK '
                 '(dotnet-install.sh or actions/setup-dotnet), not a source-built one such as Homebrew\'s.')
    hactool = work.root / 'hactool'
    if not (hactool / 'hactool').is_file():
        run([sys.executable, ROOT / 'tools/build_hactool.py', '--src', work.src / 'hactool-git', '--out', hactool],
            env=env)
    ffx = work.root / 'ffx'
    saved = os.environ.get('PATH')
    os.environ['PATH'] = env['PATH']
    try:
        ffx_sdk.header(ffx)
    finally:
        os.environ['PATH'] = saved
    return xlate, hactool, ffx


def build_python(work, env, resources):
    """python-build-standalone with the installer's packages, without pip, tests, IDLE or Tk."""
    base = work.unpack('python')
    stdlib = resources / 'python/lib' / PYTHON
    copy(base / 'bin' / PYTHON, resources / 'python/bin' / PYTHON)
    shutil.copytree(base / 'lib' / PYTHON, stdlib, ignore=STDLIB_SKIP)
    shutil.rmtree(stdlib / 'site-packages', ignore_errors=True)
    run([base / 'bin' / PYTHON, '-m', 'pip', 'install', '--quiet', '--disable-pip-version-check', '--no-compile',
         '--only-binary', ':all:', '--no-deps', '--target', stdlib / 'site-packages', '-r',
         ROOT / 'tools/requirements-installer.txt'], env=dict(env, PIP_NO_INPUT='1'))
    for junk in [*(stdlib / 'site-packages').rglob('__pycache__'), *(stdlib / 'site-packages').rglob('tests')]:
        if junk.is_dir():
            shutil.rmtree(junk, ignore_errors=True)
    shutil.rmtree(stdlib / 'site-packages' / 'bin', ignore_errors=True)
    return base / 'lib' / PYTHON / 'LICENSE.txt'


def build_kit(app, work, env, identity):
    resources = app / 'Contents/Resources'
    source = resources / 'source'
    # Only version-controlled runtime, lifter and catalog sources. No working-tree build products.
    names = output('git', '-C', ROOT, 'ls-files', '-z', '--', 'runtime', 'recomp', 'lang').split('\0')
    for name in names:
        if name and not name.startswith('runtime/third_party/ffx-vk-linux/') and \
                not name.endswith(('.ico', '.rc', '.manifest')):
            copy(ROOT / name, source / name)
    for tool in SCRIPTS:
        copy(ROOT / 'tools' / (tool + '.py'), source / 'tools' / (tool + '.py'))
    for tag in ('1.0.0', '1.0.1'):
        copy(ROOT / f'tools/data/expected-v{tag}.json', source / f'tools/data/expected-v{tag}.json')
    for name in ('VERSION', 'LICENSE', 'THIRD_PARTY_NOTICES.md'):
        copy(ROOT / name, source / name)
    copy(ROOT / 'tools/macos/setup_local.py', resources / 'setup_local.py')

    build_deps(work, env)
    xlate, hactool, ffx = build_tools(work, env)
    prefix = work.prefix
    for name in (ffx_sdk.HEADER, ffx_sdk.FG_HEADER):
        copy(ffx / name, source / 'build/v101' / name)
    headers = source / 'deps/include'
    copy(work.fetch('vma'), headers / 'vk_mem_alloc.h')
    for name in ('vulkan', 'vk_video'):
        shutil.copytree(prefix / 'include' / name, headers / name)
    for name in ('SDL3', 'opus', 'vpx'):
        shutil.copytree(prefix / 'include' / name, headers / name)
    for name in ('zstd.h', 'zdict.h', 'zstd_errors.h'):
        copy(prefix / 'include' / name, headers / name)

    libs = resources / 'lib'
    libs.mkdir()
    linked = [(prefix / 'lib' / f'lib{lib}.dylib').resolve() for lib in LIBS]
    for name in ('ac_xlate', 'ac_xlate.id'):
        copy(xlate / name, libs / name)
    driver = prefix / 'moltenvk' / 'libMoltenVK.dylib'
    bundle_libraries(libs, [libs / 'ac_xlate'], driver, *linked)
    # -l<name> finds deps/lib/lib<name>.dylib, a link setup_local.py points at the bundled copy beside the game
    link_names = {f'lib{lib}.dylib': path.name for lib, path in zip(LIBS, linked)}
    (source / 'deps/link-names.json').write_text(json.dumps(link_names, indent=1, sort_keys=True))
    icd = json.loads((driver.parent / 'MoltenVK_icd.json').read_text())
    icd['ICD']['library_path'] = './' + driver.name
    (libs / 'MoltenVK_icd.json').write_text(json.dumps(icd, indent=2) + '\n')
    copy(work.unpack('ninja') / 'ninja', source / 'bin/ninja')
    (source / 'bin/ninja').chmod(0o755)
    for name in ('hactool', 'LICENSE'):
        copy(hactool / name, source / 'toolchain/hactool' / name)

    python_license = build_python(work, env, resources)
    nuget = Path(env.get('NUGET_PACKAGES') or Path.home() / '.nuget/packages')
    aot = sorted(nuget.glob('runtime.osx-arm64.microsoft.dotnet.ilcompiler/*/THIRD-PARTY-NOTICES.TXT')) or \
        sorted(nuget.glob('microsoft.dotnet.ilcompiler/*/THIRD-PARTY-NOTICES.TXT'))
    if not aot:
        sys.exit(f'NativeAOT THIRD-PARTY-NOTICES.TXT not found under {nuget}')
    notices = {
        'SDL3-LICENSE.txt': work.unpack('sdl3') / 'LICENSE.txt',
        'opus-COPYING.txt': work.unpack('opus') / 'COPYING',
        'libvpx-LICENSE.txt': work.unpack('libvpx') / 'LICENSE',
        'libvpx-PATENTS.txt': work.unpack('libvpx') / 'PATENTS',
        'zstd-LICENSE.txt': work.unpack('zstd') / 'LICENSE',
        'vulkan-headers-LICENSE.txt': work.unpack('vulkan-headers') / 'LICENSE.md',
        'vulkan-loader-LICENSE.txt': work.unpack('vulkan-loader') / 'LICENSE.txt',
        'MoltenVK-LICENSE.txt': work.unpack('moltenvk') / 'LICENSE',
        'ninja-COPYING.txt': work.fetch('ninja-license'),
        'python-LICENSE.txt': python_license,
        'hactool-LICENSE.txt': hactool / 'LICENSE',
        'mbedtls-LICENSE.txt': work.src / 'hactool-git' / 'mbedtls' / 'apache-2.0.txt',
        'FidelityFX-SDK-LICENSE.txt': ffx_sdk.license_path(),
        'Ryujinx-LICENSE.txt': ROOT / 'tools/vendor/ryujinx/LICENSE.txt',
        'MacNativeGames-LICENSE.txt': work.fetch('mng-license'),
        'NativeAOT-THIRD-PARTY-NOTICES.txt': aot[-1],
    }
    for name, path in notices.items():
        copy(path, resources / 'licenses' / name)
    vma = (headers / 'vk_mem_alloc.h').read_text(encoding='utf-8').split('*/')[0]
    (resources / 'licenses/vulkan-memory-allocator-LICENSE.txt').write_text(vma.lstrip('/*') + '\n')

    exe = app / 'Contents/MacOS/AstralChainLauncher'
    exe.parent.mkdir()
    run(['clang', '-arch', 'arm64', f'-mmacosx-version-min={DEPLOYMENT_TARGET}', '-fobjc-arc', '-Wall', '-Wextra',
         '-Werror', '-Wno-deprecated-declarations', ROOT / 'tools/macos/public_launcher.m', '-framework', 'AppKit',
         '-o', exe], env=env)
    run(['sips', '-s', 'format', 'icns', ROOT / 'runtime/astralchain.ico', '--out', resources / 'Launcher.icns'],
        stdout=subprocess.DEVNULL)

    digest = hashlib.sha256()
    files = {}
    forbidden = {'astralchain', 'romfs.bin', 'romfs-index.bin', 'prod.keys', 'title.keys', 'shader-cache.pack'}
    for file in sorted(resources.rglob('*')):
        if file.is_file() and not file.is_symlink():
            rel = file.relative_to(resources)
            if file.name in forbidden or file.suffix in ('.spv', '.nsp', '.xci', '.nca') or \
                    problems_for(file, allow_large=True):
                sys.exit(f'Unexpected content in the public launcher: {rel}')
            files[str(rel)] = sha256_file(file)
            digest.update(str(rel).encode() + b'\0' + bytes.fromhex(files[str(rel)]))
    (resources / 'kit-id').write_text(digest.hexdigest())
    binaries = [exe, *libs.glob('*.dylib'), libs / 'ac_xlate', source / 'bin/ninja', source / 'toolchain/hactool/hactool',
                resources / 'python/bin' / PYTHON]
    minimum = max(minimum_macos(f) for f in binaries)
    version = (ROOT / 'VERSION').read_text().strip()
    plist = dict(CFBundleName=APP_NAME, CFBundleDisplayName=APP_NAME, CFBundleIdentifier='org.astralchain.recomp.setup',
                 CFBundleExecutable=exe.name, CFBundlePackageType='APPL', CFBundleIconFile='Launcher.icns',
                 CFBundleShortVersionString=version, CFBundleVersion=version,
                 LSMinimumSystemVersion='.'.join(map(str, minimum)), LSArchitecturePriority=['arm64'],
                 LSApplicationCategoryType='public.app-category.games', NSHighResolutionCapable=True)
    (app / 'Contents/Info.plist').write_bytes(plistlib.dumps(plist))
    sign(app, identity)
    return files, minimum


def sign(app, identity):
    """Every Mach-O inside, then the bundle: ad hoc, or Developer ID with the hardened runtime and a timestamp."""
    args = ['--force', '--sign', identity or '-']
    if identity:
        args += ['--options', 'runtime', '--timestamp']
    for path in sorted((app / 'Contents/Resources').rglob('*')):
        if path.is_file() and not path.is_symlink():
            if is_macho(path):
                run(['codesign', *args, path], stdout=subprocess.DEVNULL)
    run(['codesign', *args, app])
    run(['codesign', '--verify', '--deep', '--strict', '--verbose=2', app])


def disk_image(app, image, identity):
    stage = image.with_suffix('.stage')
    shutil.rmtree(stage, ignore_errors=True)
    stage.mkdir()
    run(['ditto', app, stage / app.name])
    (stage / 'Applications').symlink_to('/Applications')
    run(['hdiutil', 'create', '-quiet', '-fs', 'HFS+', '-format', 'UDZO', '-imagekey', 'zlib-level=9', '-volname',
         APP_NAME, '-srcfolder', stage, image])
    shutil.rmtree(stage)
    if identity:
        run(['codesign', '--force', '--sign', identity, '--timestamp', image])
        run(['codesign', '--verify', '--strict', image])
    run(['hdiutil', 'verify', '-quiet', image])


def smoke(app):
    """The bundled Python imports what the setup steps need, and its scripts parse."""
    py = app / 'Contents/Resources/python/bin' / PYTHON
    run([py, '-I', '-B', '-c', 'import numpy, lz4.frame, zstandard, cffi, cryptography.hazmat.primitives.ciphers, '
                               'compression.zstd, sqlite3, ssl; print("bundled python ok")'])
    src = app / 'Contents/Resources/source'
    run([py, '-I', '-B', '-c', 'import ast, sys, pathlib\nfor p in sys.argv[1:]: ast.parse(pathlib.Path(p).read_bytes())',
         *sorted(src.glob('tools/*.py')), *sorted(src.glob('recomp/*.py')),
         app / 'Contents/Resources/setup_local.py'])


def tool_versions(env, work):
    def first(*cmd):
        try:
            return output(*cmd).splitlines()[0]
        except (OSError, subprocess.CalledProcessError, IndexError):
            return None
    return {'clang': first('clang', '--version'), 'macos': first('sw_vers', '-productVersion'),
            'xcode': first('xcodebuild', '-version'), 'cmake': first('cmake', '--version'),
            'dotnet': first('/bin/sh', '-c', f'cd "{dotnet_dir(work)}" && "{shutil.which("dotnet", path=env["PATH"])}" --version'),
            'glslc': first(shutil.which('glslc', path=env['PATH']) or 'glslc', '--version')}


def is_macho(path):
    with path.open('rb') as f:
        return f.read(4) in MACHO


def resign(release, out, identity):
    """A release directory of an ad hoc build, signed again with identity into out, with a new disk image. Every file
    that is not Mach-O must still match the build's manifest, and nothing may have been added."""
    manifest = json.loads((release / 'manifest.json').read_text())
    staging = out.with_name(out.name + '.partial')
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir(parents=True)
    app = staging / f'{APP_NAME}.app'
    run(['ditto', release / app.name, app])
    resources = app / 'Contents/Resources'
    found = {str(f.relative_to(resources)): f for f in resources.rglob('*') if f.is_file() and not f.is_symlink()}
    found.pop('kit-id', None)
    if found.keys() != manifest['files'].keys():
        sys.exit(f'{release}: files differ from its manifest: {sorted(found.keys() ^ manifest["files"].keys())[:5]}')
    for rel, path in found.items():
        if not is_macho(path) and sha256_file(path) != manifest['files'][rel]:
            sys.exit(f'{release}: {rel} differs from its manifest')
    sign(app, identity)
    image = staging / f'{APP_NAME}.dmg'
    disk_image(app, image, identity)
    manifest['signed'] = identity
    (staging / 'manifest.json').write_text(json.dumps(manifest, indent=1) + '\n')
    (staging / 'SHA256SUMS').write_text(f'{sha256_file(image)}  {image.name}\n')
    staging.rename(out)
    print(f'{out / image.name}: signed {identity}')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, required=True, help='new release directory')
    ap.add_argument('--work', type=Path, default=ROOT / 'build/macos-release-work',
                    help='download and build cache (reused between runs)')
    ap.add_argument('--identity', help='"Developer ID Application: ..." to sign for notarization; default ad hoc')
    ap.add_argument('--resign', type=Path, metavar='RELEASE',
                    help='sign the app of an earlier ad hoc release directory with --identity instead of building')
    args = ap.parse_args()
    if sys.platform != 'darwin' or os.uname().machine != 'arm64':
        ap.error('build the macOS release on an Apple Silicon Mac')
    if args.identity and not args.identity.startswith('Developer ID Application: '):
        ap.error('--identity must be a Developer ID Application identity')
    out = args.out.resolve()
    if out.exists():
        ap.error(f'{out} exists; choose a new release directory')
    if args.resign:
        if not args.identity:
            ap.error('--resign needs --identity')
        return resign(args.resign.resolve(), out, args.identity)
    work = Work(args.work.resolve())
    env = build_env(work)
    for tool in ('cmake', 'git', 'dotnet', 'glslc', 'spirv-dis', 'spirv-val'):
        if not shutil.which(tool, path=env['PATH']):
            sys.exit(f'missing build tool: {tool} (see the docstring)')

    staging = out.with_name(out.name + '.partial')
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir(parents=True)
    app = staging / f'{APP_NAME}.app'
    files, minimum = build_kit(app, work, env, args.identity)
    smoke(app)
    image = staging / f'{APP_NAME}.dmg'
    disk_image(app, image, args.identity)
    commit = output('git', '-C', ROOT, 'rev-parse', 'HEAD')
    dirty = bool(output('git', '-C', ROOT, 'status', '--porcelain', '--untracked-files=no'))
    manifest = {
        'version': (ROOT / 'VERSION').read_text().strip(), 'commit': commit, 'dirty': dirty,
        'signed': args.identity or 'ad hoc', 'minimum_macos': '.'.join(map(str, minimum)),
        'pins': {k: {'url': v[0], 'sha256': v[1]} for k, v in PINS.items()},
        'python_requirements': (ROOT / 'tools/requirements-installer.txt').read_text().split('\n'),
        'tools': tool_versions(env, work), 'kit_id': (app / 'Contents/Resources/kit-id').read_text(), 'files': files,
    }
    (staging / 'manifest.json').write_text(json.dumps(manifest, indent=1) + '\n')
    (staging / 'SHA256SUMS').write_text(f'{sha256_file(image)}  {image.name}\n')
    staging.rename(out)
    print(f'{out / image.name}: {(out / image.name).stat().st_size / (1 << 20):.1f} MiB, macOS {manifest["minimum_macos"]}+, '
          f'kit {manifest["kit_id"][:16]}, {"signed " + args.identity if args.identity else "ad hoc"}')


if __name__ == '__main__':
    main()
