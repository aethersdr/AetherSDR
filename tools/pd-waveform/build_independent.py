#!/usr/bin/env python3
"""Build a signed independent AetherPD runtime/package; never installs or transmits."""
import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE / 'boot'))
import build as bootbuild
import bootstrap_artifact
import bundle
import release
import units


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    loaded = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(loaded)
    return loaded


def build(output, arch, firmware, source, seed, version, first):
    if output.exists():
        raise ValueError('output directory must not already exist')
    if first and arch != 'arm64':
        raise ValueError('the first-install delivery contract currently supports ARM64 only')
    output.mkdir(parents=True)
    key = Ed25519PrivateKey.from_private_bytes(seed).public_key().public_bytes_raw()
    service = module('aetherpd_service_build', ROOT / 'tools/aetherpd-service/build.py')
    service.build(output / 'service', 'arm' if arch == 'armv7' else 'arm64')
    subprocess.run([sys.executable, str(HERE / 'session/build.py'), '--arch', arch,
                    '--output', str(output / 'session')], check=True)
    dsp = module('aetherpd_dsp_build', HERE / 'build.py')
    target = dsp.ARMV7 if arch == 'armv7' else dsp.ARM64
    dsp.zig_cc(target, output / 'aether-pd', output / 'cache')
    dsp.zig_unkey_guardian(target, output / 'pd-unkey-guard', output / 'cache')
    licenses = (output / 'service/LICENSES').read_bytes() + b'\n' + dsp.licenses().encode()
    for name in ['monocypher', 'zlib']:
        candidates = [ROOT / 'third_party' / name / leaf for leaf in ['LICENCE.md', 'LICENSE', 'LICENSE.txt']]
        selected = next((p for p in candidates if p.is_file()), None)
        if selected:
            licenses += b'\n' + selected.read_bytes()
    payload_files = {}
    for name in bundle.NAMES:
        if name == 'LICENSES':
            payload_files[name] = licenses
        elif name == 'aetherpd-service':
            payload_files[name] = (output / 'service' / name).read_bytes()
        elif name in ['aether-pd', 'pd-unkey-guard']:
            payload_files[name] = (output / name).read_bytes()
        else:
            payload_files[name] = (output / 'session' / (name + '-' + arch)).read_bytes()
    payload, payload_report = bundle.assemble(payload_files, bundle.ARCH[arch], source, seed)
    (output / 'payload.bundle').write_bytes(payload)
    for entry in ['pd_boot.c', 'pd_update.c']:
        bootbuild.build(output / 'boot', arch, entry, key)
    files = {'pd-boot': (output / 'boot/pd-boot').read_bytes(),
             'pd-update': (output / 'boot/pd-update').read_bytes(), 'payload.bundle': payload,
             'BOOT-LICENSES.txt': (ROOT / 'LICENSE').read_bytes() + b'\n' +
                (HERE / 'boot/BOOT-LICENSES.txt').read_bytes(),
             **{n: text.encode() for n, text in units.render(arch, True, True, True).items()}}
    profile = 'flex6300' if arch == 'armv7' else 'flex8600'
    artifact, release_report = release.assemble(files, profile, firmware, source, seed,
        managed_startup=True, origin_recovery=True, generation_selection=True, control_restart=True)
    (output / 'candidate.release').write_bytes(artifact)
    (output / 'publisher-key').write_bytes(key)
    (output / 'release-digest').write_bytes(bundle.blake(artifact))
    verifier = bootbuild.build(output / 'verify', 'host', 'release_check.c')
    subprocess.run([str(verifier), str(output / 'candidate.release'), str(output / 'publisher-key'),
                    str(bundle.ARCH[arch]), str(release.PROFILES[profile][1]), firmware,
                    str(output / 'release-digest')], check=True)
    if first:
        package = output / 'package'
        package.mkdir()
        worker = bootbuild.build(output / 'worker', arch, 'pd_install_worker.c', key)
        (package / 'worker.envelope').write_bytes(bootstrap_artifact.assemble(
            worker.read_bytes(), bundle.ARCH[arch], 1, source, bundle.blake(artifact), seed))
        (package / 'candidate.release').write_bytes(artifact)
        for entry in ['pd_first_request.c', 'pd_accept.c', 'pd_deliver.c', 'pd_send.c']:
            binary = bootbuild.build(output / 'delivery', arch, entry, key)
            shutil.copyfile(binary, package / binary.name)
        carrier = output / 'delivery/pd-carrier'
        carrier_env = dict(os.environ, CGO_ENABLED='0', GOOS='linux', GOARCH='arm64',
                           GOTOOLCHAIN='go1.27.1', GOPROXY='off')
        carrier_env.pop('GOARM', None)
        subprocess.run(['go', 'build', '-trimpath', '-buildvcs=false', '-ldflags=-s -w',
                        '-o', str(carrier), '.'], cwd=HERE / 'carrier', env=carrier_env, check=True)
        shutil.copyfile(carrier, package / 'pd-carrier')
        (package / 'LICENSES').write_bytes(licenses)
        names = ['worker.envelope', 'candidate.release', 'pd-first-request', 'pd-accept',
                 'pd-carrier', 'pd-send', 'pd-deliver', 'LICENSES']
        pins = {n: {'size': (package / n).stat().st_size,
                    'sha256': hashlib.sha256((package / n).read_bytes()).hexdigest()} for n in names}
        (output / 'first-selection.json').write_text(json.dumps({'version': version,
            'firmware': firmware, 'profile': 1, 'publisher_key': key.hex(), 'files': pins}, indent=2) + '\n')
    report = {'payload': payload_report, 'release': release_report, 'installed': False,
              'service_port': 48995, 'remote_access_actions': [], 'rf_actions': [],
              'first_install_package': first, 'native_release_verification_passed': True}
    (output / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--arch', choices=['arm64', 'armv7'], required=True)
    parser.add_argument('--firmware', required=True)
    parser.add_argument('--source-sha256', required=True)
    parser.add_argument('--signing-seed', type=Path, required=True)
    parser.add_argument('--version', default='0.1.0-independent1')
    parser.add_argument('--first-install', action='store_true')
    args = parser.parse_args()
    seed = bootstrap_artifact.bounded_file(args.signing_seed, 32, 32, private=True)
    source = bytes.fromhex(args.source_sha256)
    if len(source) != 32:
        parser.error('source hash must contain exactly 32 bytes')
    build(args.output.resolve(), args.arch, args.firmware, source, seed, args.version, args.first_install)
