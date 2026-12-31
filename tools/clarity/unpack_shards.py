"""Every clip of the train-clean-100 parquet shards in data/pq: data/hf under CLARITY_WORK."""
import pyarrow.parquet as pq, glob, os
R=os.environ.get('CLARITY_WORK', '.')+'/data/hf'; os.makedirs(R, exist_ok=True); n=0
for f in sorted(glob.glob(os.path.dirname(R)+'/pq/*.parquet')):
    for b in pq.ParquetFile(f).iter_batches(200, columns=['id','text','speaker_id','audio']):
        for r in b.to_pylist():
            d=f"{R}/{int(r['speaker_id'])}"; os.makedirs(d,exist_ok=True); i=''.join(c for c in r['id'] if c.isalnum() or c=='-'); open(f'{d}/{i}.flac','wb').write(r['audio']['bytes']); open(f'{R}/all.txt','a').write(f"{int(r['speaker_id'])}/{i} {r['text']}\n"); n+=1
print(n, len(os.listdir(R))-1)
