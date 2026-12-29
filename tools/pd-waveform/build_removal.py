#!/usr/bin/env python3
"""Build a purpose-3, exact-release removal distribution. Never installs or removes."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE/'boot'))
import bootstrap_artifact
import build as native
import bundle


def build(output,current,seed):
    if output.exists():raise ValueError('output already exists')
    raw=bootstrap_artifact.bounded_file(current,432,18*1024*1024)
    if raw[:8]!=b'AEPDR005' or int.from_bytes(raw[8:12],'big')!=64 or int.from_bytes(raw[48:52],'big')!=1:
        raise ValueError('only the qualified ARM64 release contract is supported')
    key=Ed25519PrivateKey.from_private_bytes(seed).public_key().public_bytes_raw()
    firmware=raw[52:80].rstrip(b'\0').decode('ascii');source=raw[16:48];digest=bundle.blake(raw)
    output.mkdir(parents=True);package=output/'package';package.mkdir()
    (output/'publisher-key').write_bytes(key);(output/'release-digest').write_bytes(digest)
    verifier=native.build(output/'verify','host','release_check.c')
    subprocess.run([str(verifier),str(current),str(output/'publisher-key'),'64','1',firmware,str(output/'release-digest')],check=True)
    worker=native.build(output/'worker','arm64','pd_remove_worker.c',key)
    (package/'worker.envelope').write_bytes(bootstrap_artifact.assemble(worker.read_bytes(),64,3,source,digest,seed))
    (package/'candidate.release').write_bytes(raw)
    for entry in ['pd_remove_request.c','pd_accept.c','pd_send.c','pd_deliver.c']:
        program=native.build(output/'delivery','arm64',entry,key)
        shutil.copyfile(program,package/('pd-first-request' if entry=='pd_remove_request.c' else program.name))
    env=dict(os.environ,CGO_ENABLED='0',GOOS='linux',GOARCH='arm64',GOTOOLCHAIN='go1.27.1',GOPROXY='off')
    env.pop('GOARM',None)
    subprocess.run(['go','build','-trimpath','-buildvcs=false','-ldflags=-s -w','-o',str(package/'pd-carrier'),'.'],cwd=HERE/'carrier',env=env,check=True)
    root=HERE.parents[1];go_root=subprocess.check_output(['go','env','GOROOT'],env=env,text=True).strip()
    (package/'LICENSES').write_bytes((root/'LICENSE').read_bytes()+b'\n'+(HERE/'boot/BOOT-LICENSES.txt').read_bytes()+b'\n'+(Path(go_root)/'LICENSE').read_bytes())
    names=['worker.envelope','candidate.release','pd-first-request','pd-accept','pd-carrier','pd-send','pd-deliver','LICENSES']
    pins={name:{'size':(package/name).stat().st_size,'sha256':hashlib.sha256((package/name).read_bytes()).hexdigest()} for name in names}
    selection={'version':'0.1.0-removal1','firmware':firmware,'profile':1,'publisher_key':key.hex(),'files':pins}
    (output/'selection.json').write_text(json.dumps(selection,indent=2)+'\n')
    verifier=native.build(output/'verify','host','bootstrap_artifact_check.c')
    (output/'target-source-digest').write_bytes(source)
    subprocess.run([str(verifier),str(package/'worker.envelope'),str(output/'publisher-key'),'64','3',str(output/'target-source-digest'),str(output/'release-digest')],check=True)
    (output/'build-report.json').write_text(json.dumps({'purpose':'remove','role':3,'selection':selection,'target_release_blake2b_256':digest.hex(),'installed':False,'rf_commands':[]},indent=2)+'\n')

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--output',type=Path,required=True);parser.add_argument('--current-release',type=Path,required=True);parser.add_argument('--signing-seed',type=Path,required=True)
    args=parser.parse_args();build(args.output.resolve(),args.current_release.resolve(),bootstrap_artifact.bounded_file(args.signing_seed,32,32,private=True))
