"""Clips of 5 to 30 words, up to 30 a speaker and shard, from LibriSpeech train-clean-100: data/hf3 under CLARITY_WORK."""
import io, os, re, sys, urllib.request, pyarrow.parquet as pq
from concurrent.futures import ThreadPoolExecutor
B='https://huggingface.co/datasets/openslr/librispeech_asr/resolve/refs%2Fconvert%2Fparquet/'; O=os.environ.get('CLARITY_WORK', '.')+'/data/hf3/'; os.makedirs(O, exist_ok=True)
class R(io.RawIOBase):
    def __init__(s,u):
        s.u=u; s.p=0; r=urllib.request.urlopen(urllib.request.Request(u,headers={'Range':'bytes=0-0'}),timeout=60); s.n=int(r.headers['Content-Range'].split('/')[1]); s.u=r.geturl()
    def seekable(s): return True
    def readable(s): return True
    def tell(s): return s.p
    def seek(s,o,w=0): s.p=o if w==0 else s.p+o if w==1 else s.n+o; return s.p
    def read(s,k=-1):
        k=s.n-s.p if k is None or k<0 else min(k,s.n-s.p)
        if k<=0: return b''
        for t in range(4):
            try: d=urllib.request.urlopen(urllib.request.Request(s.u,headers={'Range':f'bytes={s.p}-{s.p+k-1}'}),timeout=120).read(); break
            except Exception:
                if t==3: raise
        s.p+=len(d); return d
def job(p):
    out=[]; cnt={}
    try:
        f=pq.ParquetFile(R(B+p)); g=f.num_row_groups
        for i in range(g):
            t=f.read_row_group(i,columns=['audio','text','speaker_id','id']).to_pylist(); n=0
            for r in t:
                w=r['text'].split(); b=r['audio']['bytes']
                if not re.fullmatch(r'\d+-\d+-\d+',r['id'],re.ASCII): continue   # it becomes a file name
                if 5<=len(w)<=30 and cnt.get(r['speaker_id'],0)<30 and len(b)<260000: open(O+r['id']+'.flac','wb').write(b); out.append(r['id']+' '+r['text']); cnt[r['speaker_id']]=cnt.get(r['speaker_id'],0)+1
    except Exception as e: print('FAIL',p,repr(e)[:150],flush=True)
    return out
P=[f'clean/train.100/{i:04d}.parquet' for i in range(14)]
if len(sys.argv)>1: P=P[:int(sys.argv[1])]
with ThreadPoolExecutor(8) as ex: L=[l for o in ex.map(job,P) for l in o]
open(O+'all.txt','w').write('\n'.join(L)+'\n'); print(len(L),'clips',len({l.split('-')[0] for l in L}),'speakers',flush=True)
