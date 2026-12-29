#!/usr/bin/env python3
"""Build only the independent AetherPD service; no radio or Tailscale actions."""
import argparse
import json
import os
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent


def build(output, arch):
    output.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, CGO_ENABLED='0', GOOS='linux', GOARCH=arch,
               GOARM='7', GOTOOLCHAIN='go1.27.1', GOPROXY='off', LC_ALL='C')
    dependencies = subprocess.check_output(
        ['go', 'list', '-mod=vendor', '-deps', '-f', '{{.ImportPath}}', '.'],
        cwd=HERE, env=env, text=True).splitlines()
    allowed = ('github.com/aethersdr/AetherSDR/tools/aetherpd-service',
               'golang.org/x/crypto/blake2b', 'golang.org/x/sys/cpu', 'golang.org/x/sys/unix')
    foreign = [name for name in dependencies if '.' in name.split('/')[0] and name not in allowed]
    if foreign:
        raise ValueError('unexpected service dependency: ' + ', '.join(foreign))
    subprocess.run(['go', 'build', '-mod=vendor', '-trimpath', '-buildvcs=false',
                    '-ldflags=-s -w', '-o', str(output / 'aetherpd-service'), '.'],
                   cwd=HERE, env=env, check=True)
    licenses = ['AetherPD service is part of AetherSDR, licensed under GNU GPL v3.\n']
    for module in ['golang.org/x/crypto', 'golang.org/x/sys']:
        licenses += ['\n' + module + '\n', (HERE / 'vendor' / module / 'LICENSE').read_text()]
    go_root = subprocess.check_output(['go', 'env', 'GOROOT'], cwd=HERE, env=env, text=True).strip()
    licenses += ['\nGo standard library\n', (Path(go_root) / 'LICENSE').read_text()]
    (output / 'LICENSES').write_text(''.join(licenses))
    (output / 'dependencies.json').write_text(json.dumps(dependencies, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--arch', choices=['amd64', 'arm64', 'arm'], required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    build(args.output.resolve(), args.arch)
