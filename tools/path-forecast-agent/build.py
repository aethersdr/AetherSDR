#!/usr/bin/env python3
"""Build AetherForecast: one static program, and the container image for
FLEX-8000 radios (arm64).

    python3 -I build.py --output OUT_DIR [--host]

Needs zig 0.17.0 on the PATH, as tools/wspr-agent/build.py does. --host also
builds a native binary for test_agent.py.
"""
import argparse
import concurrent.futures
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
ZIG = '0.17.0'
SOURCES = ['agent.cpp', 'history.cpp', 'solar.cpp', 'forecast.cpp', 'embed.cpp']
ENGINE = ['PathForecast.cpp', 'PathForecastModel.cpp']  # of src/core, unchanged
FLAGS = ['-std=c++23', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-c23-extensions', '-ffp-contract=off', '-ffunction-sections',
         '-fdata-sections', f'-ffile-prefix-map={ROOT}=.']
LINK = ['-static', '-s', '-Wl,--gc-sections', '-Wl,--build-id=none']
# The radio's processor (BCM2711) is a Cortex-A72 without the AES and SHA instructions.
ARM64 = ['-target', 'aarch64-linux-musl', '-mcpu=cortex_a72-aes-sha2']
HOST = ['-target', 'x86_64-linux-musl']


def zig(args, cache):
    env = dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(cache), ZIG_LOCAL_CACHE_DIR=str(cache))
    subprocess.run(['zig', *args], check=True, env=env, cwd=ROOT)


def program(target, out, stage, cache, page, weights):
    """Objects in parallel, then one link. https.zig is an object of its own."""
    embed = [f'-DPAGE_FILE="{page.resolve()}"']
    if weights:
        digest = hashlib.sha256(weights.read_bytes()).hexdigest()
        embed += [f'-DWEIGHTS_FILE="{weights.resolve()}"', f'-DWEIGHTS_ID="{digest[:12]}"']
    objects = [stage / f'{out.name}-{n}.o' for n in [*SOURCES, *ENGINE, 'https.zig']]
    include = ['-I', str(HERE / 'qtlite'), '-I', str(ROOT / 'src'), '-I', str(ROOT / 'src' / 'core')]
    jobs = []
    for name, obj in zip(SOURCES, objects):
        extra = embed if name == 'embed.cpp' else include if name == 'forecast.cpp' else []
        jobs.append(['c++', *target, *FLAGS, *extra, '-c', '-o', str(obj), str(HERE / name)])
    for name, obj in zip(ENGINE, objects[len(SOURCES):]):
        jobs.append(['c++', *target, *FLAGS, *include, '-c', '-o', str(obj), str(ROOT / 'src' / 'core' / name)])
    jobs.append(['build-obj', '-target', target[1], *target[2:], '-OReleaseSafe',
                 '-fstrip', '-lc', f'-femit-bin={objects[-1]}', str(HERE / 'https.zig')])
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        list(pool.map(lambda job: zig(job, cache), jobs))
    zig(['c++', *target, *LINK, '-o', str(out), *map(str, objects)], cache)


def licenses():
    text = subprocess.run(['zig', 'env'], capture_output=True, text=True, check=True).stdout
    lib = pathlib.Path(re.search(r'"?lib_dir"?\s*[:=]\s*"([^"]+)"', text).group(1))
    parts = [('musl libc', lib / 'libc' / 'musl' / 'COPYRIGHT'), ('libc++', lib / 'libcxx' / 'LICENSE.TXT'),
             ('the Zig standard library', lib.parent / 'LICENSE'),
             ('GNU General Public License, version 3', ROOT / 'LICENSE')]
    rule = '=' * 64
    return ('AetherForecast is part of AetherSDR, licensed under the GNU GPL v3\n'
            '(https://github.com/aethersdr/AetherSDR). The binary is linked statically\n'
            'with musl libc, libc++ and the Zig standard library. Their licenses follow, then the GNU GPL v3.\n\n'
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
    ap.add_argument('--weights', type=pathlib.Path, help='trained weights; without them there is no forecast')
    a = ap.parse_args()
    a.output = a.output.resolve()  # zig runs in another folder
    found = subprocess.run(['zig', 'version'], capture_output=True, text=True, check=True).stdout.strip()
    if found != ZIG:
        ap.error(f'needs zig {ZIG}, not {found}')
    a.output.mkdir(parents=True, exist_ok=True)
    version = re.search(r'#define AGENT_VERSION "([^"]+)"', (HERE / 'agent.cpp').read_text()).group(1)
    with tempfile.TemporaryDirectory(prefix='aether-forecast-') as t:
        stage = pathlib.Path(t)
        cache = pathlib.Path(os.environ.get('AETHER_ZIG_CACHE', stage / 'cache')).resolve()
        if a.host:
            program(HOST, a.output / 'aether-forecast-host', stage, cache, a.page, a.weights)
        binary = stage / 'aether-forecast'
        program(ARM64, binary, stage, cache, a.page, a.weights)
        image = build_image(NAME, [('aether-forecast', binary.read_bytes(), 0o755), ('LICENSES', licenses(), 0o644)],
                            version, [])
        path = a.output / f'{NAME}-{version}.tar.gz'
        path.write_bytes(image)
        print(f'{hashlib.sha256(image).hexdigest()}  {len(image)}  {path}')


if __name__ == '__main__':
    main()
