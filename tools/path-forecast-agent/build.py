#!/usr/bin/env python3
"""Build AetherForecast: one static program, and the container image for
FLEX-8000 and Aurora radios (arm64).

    python3 -I build.py --output OUT_DIR [--host]

Needs zig 0.17.0 on the PATH, as tools/wspr-agent/build.py does. --host also
builds a native binary for test_agent.py.
"""
import argparse
import hashlib
import importlib.util
import os
import pathlib
import re
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent.parent
NAME = 'AetherForecast'
SOURCES = ['agent.cpp', 'history.cpp']
FLAGS = ['-std=c++23', '-O2', '-Wall', '-Wextra', '-Werror', '-ffp-contract=off', '-ffunction-sections',
         '-fdata-sections', f'-ffile-prefix-map={ROOT}=.']
LINK = ['-static', '-s', '-Wl,--gc-sections', '-Wl,--build-id=none']
ARM64 = ['-target', 'aarch64-linux-musl', '-mcpu=cortex_a72']
HOST = ['-target', 'x86_64-linux-musl']


def zig(args, cache):
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(cache), ZIG_LOCAL_CACHE_DIR=str(cache))
    subprocess.run(['zig', *args], check=True, env=env, cwd=ROOT)


def page_source(stage, page):
    data = page.read_bytes()
    out = stage / 'page.cpp'
    out.write_text('#include <cstddef>\nextern const char kPage[] = {'
                   + ','.join(str(b if b < 128 else b - 256) for b in data)
                   + f'}};\nextern const std::size_t kPageSize = {len(data)};\n')
    return out


def program(target, out, stage, cache, page):
    zig(['c++', *target, *FLAGS, *LINK, '-o', str(out), *[str(HERE / s) for s in SOURCES],
         str(page_source(stage, page))], cache)


def licenses():
    text = subprocess.run(['zig', 'env'], capture_output=True, text=True, check=True).stdout
    lib = pathlib.Path(re.search(r'"?lib_dir"?\s*[:=]\s*"([^"]+)"', text).group(1))
    parts = [('musl libc', lib / 'libc' / 'musl' / 'COPYRIGHT'), ('libc++', lib / 'libcxx' / 'LICENSE.TXT'),
             ('GNU General Public License, version 3', ROOT / 'LICENSE')]
    rule = '=' * 64
    return ('AetherForecast is part of AetherSDR, licensed under the GNU GPL v3\n'
            '(https://github.com/aethersdr/AetherSDR). The binary is linked statically\n'
            'with musl libc and libc++. Their licenses follow, then the GNU GPL v3.\n\n'
            + '\n'.join(f'{rule}\n{n}\n{rule}\n{p.read_text(encoding="utf-8")}' for n, p in parts)).encode()


def build_image(*args):
    spec = importlib.util.spec_from_file_location('mkimage', HERE.parent / 'flex-tailnet-shim' / 'mkimage.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.build_image(*args)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--output', required=True, type=pathlib.Path)
    ap.add_argument('--host', action='store_true')
    ap.add_argument('--page', type=pathlib.Path, default=HERE / 'web' / 'index.html')
    a = ap.parse_args()
    a.output.mkdir(parents=True, exist_ok=True)
    version = re.search(r'#define AGENT_VERSION "([^"]+)"', (HERE / 'agent.cpp').read_text()).group(1)
    with tempfile.TemporaryDirectory(prefix='aether-forecast-') as t:
        stage = pathlib.Path(t)
        cache = pathlib.Path(os.environ.get('AETHER_ZIG_CACHE', stage / 'cache'))
        if a.host:
            program(HOST, a.output / 'aether-forecast-host', stage, cache, a.page)
        binary = stage / 'aether-forecast'
        program(ARM64, binary, stage, cache, a.page)
        image = build_image(NAME, [('aether-forecast', binary.read_bytes(), 0o755), ('LICENSES', licenses(), 0o644)],
                            version, [])
        path = a.output / f'{NAME}-{version}.tar.gz'
        path.write_bytes(image)
        print(f'{hashlib.sha256(image).hexdigest()}  {len(image)}  {path}')


if __name__ == '__main__':
    main()
