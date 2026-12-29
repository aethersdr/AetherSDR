#!/usr/bin/env python3
"""Fixed removal protocol and namespace worker: never connects to a radio."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import tempfile
import unittest
import approval
import bundle
import release
import units
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

CHECKER = None
WORKER = None
SEED = hashlib.sha256(b'AetherPD fixed removal worker fixture, never shipping').digest()
KEY = Ed25519PrivateKey.from_private_bytes(SEED).public_key().public_bytes_raw()
OWNER = hashlib.sha256(b'a' * 64).digest()
INSTALLATION = b'i' * 32
NONCE = b'n' * 32

def build_release():
    executable = bytearray(64); executable[:7] = b'\x7fELF\x02\x01\x01'
    struct.pack_into('<HH', executable, 16, 2, 183)
    payload, _ = bundle.assemble({n: b'fixture license' if n == 'LICENSES' else bytes(executable) for n in bundle.NAMES}, 64, bytes(32), SEED)
    definitions = units.render('arm64', True, True, True)
    raw, _ = release.assemble({'pd-boot': bytes(executable), 'pd-update': bytes(executable), 'payload.bundle': payload,
        'BOOT-LICENSES.txt': b'fixture', **{n: t.encode() for n, t in definitions.items()}},
        'flex8600', '4.3.16.42034', bytes(32), SEED, managed_startup=True, origin_recovery=True, generation_selection=True, control_restart=True)
    return raw, definitions

class RemovalTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='pd-remove-'); self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.release, self.definitions = build_release()
        self.plan = b'PDRMV001' + approval.encode(1, '4.3.16.42034', 'fixture-8600', bundle.blake(self.release)) + INSTALLATION + KEY + NONCE + bundle.blake(OWNER)
        self.plan += hashlib.blake2b(self.plan, key=OWNER, digest_size=32).digest()
        self.control = dict(name='aetherpd-fixture', service='aetherpd', schema=1, token_sha256=OWNER.hex(), installation_id=INSTALLATION.hex())
    def invoke(self, kind, data, expected=0):
        input_path = self.root / 'input'; plan = self.root / 'plan'
        input_path.write_bytes(data); plan.write_bytes(self.plan)
        args = [str(CHECKER), kind, str(input_path)] + ([] if kind == 'plan' else [str(plan)])
        r = subprocess.run(args, capture_output=True, timeout=5)
        self.assertEqual(r.returncode, expected, r.stderr.decode(errors='replace')); return r.stdout
    def test_exact_plan_contract(self):
        self.invoke('plan', self.plan)
        for i in [0, 8, 12, 20, 76]:
            raw = bytearray(self.plan); raw[i] ^= 255; self.invoke('plan', raw, 1)
        for start in [148, 180, 212, 244]:
            raw = bytearray(self.plan); raw[start:start+32] = bytes(32); self.invoke('plan', raw, 1)
        for raw in [self.plan[:-1], self.plan+b'\0', b'PDFST001'+self.plan[8:]]:
            self.invoke('plan', raw, 1)
    def test_control_identity_and_exact_json(self):
        raw = json.dumps(self.control).encode(); self.invoke('control', raw)
        for key, value in [('service','tailscale'),('schema',2),('installation_id','00'*32),('installation_id','ab'*32),('token_sha256','AB'*32)]:
            self.invoke('control', json.dumps(dict(self.control, **{key:value})).encode(), 1)
        for raw in [raw+b'{}', raw[:-1]+b',"schema":1}', raw[:-1], b'{}']:
            self.invoke('control', raw, 1)
    def test_receipt_authenticates_complete_exact_attempt(self):
        raw = self.invoke('receipt', json.dumps(self.control).encode())
        expected = b'PDRMD001'+bundle.blake(self.plan)+INSTALLATION+NONCE+bytes(8)
        self.assertEqual(raw, expected+hashlib.blake2b(expected, key=OWNER, digest_size=32).digest())
    def fixture(self):
        root = self.root
        for name in ['fixture/stage','var/lib/smartsdr/aetherpd/state','var/lib/smartsdr/aetherpd/slots',
                     'etc/systemd/system/multi-user.target.wants','run/aetherpd/bin','var/lib/tailscale','proc','dev']:
            (root/name).mkdir(parents=True, exist_ok=True)
        (root/'fixture/stage').chmod(0o700); (root/'var/lib/smartsdr/aetherpd/state').chmod(0o700)
        for name, data, mode in [('fixture/worker', WORKER.read_bytes(), 0o700),('fixture/plan',self.plan,0o600),
                ('fixture/release',self.release,0o600),('var/lib/smartsdr/aetherpd/state/control.json',json.dumps(self.control).encode(),0o600),
                ('var/lib/smartsdr/aetherpd/intent',hashlib.sha256(b'fixed original intent').digest(),0o600),
                ('var/lib/smartsdr/aetherpd/slots/A.bundle',b'owned payload',0o600),('run/aetherpd/bin/aetherpd-service',b'owned executable',0o755),
                ('var/lib/tailscale/state',b'UNRELATED IDENTITY',0o600),('etc/systemd/system/remote-access.service',b'UNRELATED SERVICE',0o644)]:
            p=root/name;p.write_bytes(data);p.chmod(mode)
        for name, text in self.definitions.items():
            p=root/'etc/systemd/system'/name;p.write_text(text);p.chmod(0o644)
        (root/'etc/systemd/system/multi-user.target.wants/aetherpd-shim.service').symlink_to('../aetherpd-shim.service')
        s=socket.socket(socket.AF_UNIX);s.bind(str(root/'run/aetherpd/start.sock'));s.close()
    def worker(self, expected=0):
        r=subprocess.run(['bwrap','--unshare-user','--uid','0','--gid','0','--unshare-pid','--unshare-net','--unshare-ipc','--unshare-uts',
            '--bind',str(self.root),'/', '--proc','/proc','--dev','/dev','--die-with-parent','--clearenv','--chdir','/','/fixture/worker'],capture_output=True,timeout=20)
        self.assertEqual(r.returncode,expected,r.stderr.decode(errors='replace'));return r
    def unrelated(self):
        self.assertEqual((self.root/'var/lib/tailscale/state').read_bytes(),b'UNRELATED IDENTITY')
        self.assertEqual((self.root/'etc/systemd/system/remote-access.service').read_bytes(),b'UNRELATED SERVICE')
    def removed(self):
        self.assertFalse((self.root/'var/lib/smartsdr/aetherpd').exists()); self.assertFalse((self.root/'run/aetherpd').exists())
        for name in self.definitions:self.assertFalse((self.root/'etc/systemd/system'/name).exists())
        self.assertFalse((self.root/'etc/systemd/system/multi-user.target.wants/aetherpd-shim.service').is_symlink())
        self.assertFalse((self.root/'var/lib/smartsdr/.aetherpd-removal.lock').exists())
        expected=self.invoke('receipt',json.dumps(self.control).encode())
        self.assertEqual((self.root/'var/lib/smartsdr/.aetherpd-removal').read_bytes(),expected);self.unrelated()
    def test_changed_nonce_cannot_reuse_public_owner_commitment(self):
        self.fixture()
        plan=bytearray(self.plan);plan[212]^=1;self.plan=bytes(plan)
        (self.root/'fixture/plan').write_bytes(self.plan)
        self.worker(3)
        self.assertTrue((self.root/'var/lib/smartsdr/aetherpd/state/control.json').exists());self.unrelated()
    def test_unretired_arp_journal_prevents_deletion(self):
        self.fixture();(self.root/'run/.aetherpd-fixed-arp.8600').write_bytes(b'owned unresolved neighbour')
        (self.root/'run/.aetherpd-fixed-arp.8600').chmod(0o600)
        self.worker(4);self.assertTrue((self.root/'var/lib/smartsdr/aetherpd').exists());self.unrelated()
    def test_full_fixed_scope_and_idempotence(self):
        self.fixture();self.worker();self.removed();self.worker();self.removed()
    def test_unknown_state_is_preserved_before_effects(self):
        self.fixture();state=self.root/'var/lib/smartsdr/aetherpd/state';(state/'tsnet').mkdir()
        self.worker(3);self.unrelated();self.assertTrue((self.root/'etc/systemd/system/multi-user.target.wants/aetherpd-shim.service').is_symlink())
        self.assertFalse((self.root/'var/lib/smartsdr/.aetherpd-removal').exists())
    def test_symlink_cannot_target_unrelated_data(self):
        self.fixture();(self.root/'var/lib/smartsdr/aetherpd/foreign').symlink_to('/var/lib/tailscale/state')
        self.worker(3);self.unrelated();self.assertTrue((self.root/'var/lib/smartsdr/aetherpd').exists())
    def test_active_transmit_refuses_before_effects(self):
        self.fixture();(self.root/'fixture/transmitting').touch();self.worker(3);self.unrelated()
        self.assertFalse((self.root/'var/lib/smartsdr/.aetherpd-removal').exists())
    def test_stale_owner_refuses_before_effects(self):
        self.fixture();p=self.root/'var/lib/smartsdr/aetherpd/state/control.json';p.write_text(json.dumps(dict(self.control,token_sha256=hashlib.sha256(b'b'*64).hexdigest())))
        self.worker(3);self.unrelated();self.assertFalse((self.root/'var/lib/smartsdr/.aetherpd-removal').exists())
    def test_crash_resume_boundaries(self):
        for point in ['journal','runtime','store','units','receipt']:
            with self.subTest(point=point):
                # Each independent namespace begins from the same installed fixture.
                with tempfile.TemporaryDirectory(prefix='pd-remove-crash-') as name:
                    previous=self.root;self.root=Path(name);self.fixture();(self.root/'fixture/fault').write_text(point)
                    r=subprocess.run(['bwrap','--unshare-user','--uid','0','--gid','0','--unshare-pid','--unshare-net','--unshare-ipc','--unshare-uts','--bind',name,'/','--proc','/proc','--dev','/dev','--die-with-parent','--clearenv','--chdir','/','/fixture/worker'],capture_output=True,timeout=20)
                    self.assertIn(r.returncode,[-signal.SIGKILL,128+signal.SIGKILL],r.stderr)
                    (self.root/'fixture/fault').unlink();self.worker();self.removed();self.root=previous

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--checker',type=Path,required=True);parser.add_argument('--worker',type=Path,required=True)
    args,rest=parser.parse_known_args();CHECKER=args.checker.resolve();WORKER=args.worker.resolve();unittest.main(argv=[__file__,*rest])
