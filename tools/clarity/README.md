# AetherVoice's training scripts

These made `resources/clarity/tx-clarity.bin`. The build and the app do not use
them. `docs/architecture/tx-clarity.md` describes the stage and the file.

| File | What it is |
|---|---|
| `model3.py` | The shipped network and its signal path, 16 kHz |
| `model.py`, `model2.py` | The 8 kHz networks it grew from |
| `gtrain.py`, `gtrain3.py` | The trainers for those and for `model3` |
| `asr.py` | The speech recognizers that judge the audio |
| `unpack_shards.py`, `fetch_clips.py` | The speech clips |
| `../clarity_weights.py` | Checkpoint to weight file, and the checks |

They are research scripts, kept as they ran: only paths and file descriptions
were changed.

## What you need

A CUDA GPU with 12 GB, and Python with numpy, scipy, soundfile, torch,
transformers and pyarrow. Set `CLARITY_WORK` to a work folder with `models/`,
`out/` and:

- `data/pq/`: shards 0000, 0003, 0006 and 0009 of LibriSpeech `train-clean-100`
  (parquet, Hugging Face `openslr/librispeech_asr`). `unpack_shards.py` makes
  `data/hf` of them, and `fetch_clips.py` downloads `data/hf3`.
- `data-val/`: recordings the trainers score as they go. They are not in the
  repository. `val.json` lists, for each: `id`, `spk`, `text`, `t0` and `t1` (the
  sentence, in seconds) and `delay` by chain. `<id>.in.wav` is the voice and
  `<id>.b2.wav` the same through the chain to beat, both 48 kHz. They only
  report progress: no gradient comes from them.

Set `CLARITY_MODELS` to a folder with the recognizers:

| Folder | Hugging Face |
|---|---|
| `moon` | `UsefulSensors/moonshine-base` |
| `mtiny` | `UsefulSensors/moonshine-tiny` |
| `wtiny` | `openai/whisper-tiny.en` |
| `swbd` | `facebook/wav2vec2-large-robust-ft-swbd-300h` |

`openai/whisper-base.en` comes from the Hugging Face cache.

## The runs

Each starts from the one before:

```bash
gtrain.py n1 steps=4000 bs=16
gtrain.py m1 steps=6000 rec=Whisper,Moon init=n1 lr=1.5e-3 n=8000 every=500
gtrain.py p1 model=model2 jump=1 data=hf,hf3 n=15000 steps=12000 init=m1-6000 \
  lr=1.5e-3 every=1000 rec=Whisper,Moon
gtrain.py r1 model=model2 jump=1 data=hf,hf3 n=15000 steps=9000 init=p1-12000 \
  lr=1.2e-3 every=1000 sec=13 bs=12 rec=Whisper,Moon,Swbd,WTiny,MTiny
gtrain3.py x1 jump=1 data=hf,hf3 n=9000 steps=8000 init=r1-9000 lr=1.2e-3 \
  every=1000 sec=13 bs=12 rec=Whisper,Moon,Swbd,WTiny,MTiny nclean=3 wclean=2.0
clarity_weights.py export x1-8000.pt tx-clarity.bin \
  --model model3.py --look 1 --drive 10 --passes 3
```

The last command, on the original checkpoint, gives the shipped file byte for
byte. Training again gives a similar network and not the same bytes: GPU
arithmetic is not repeatable, and `gtrain.py` was still being changed between
the first runs. The checkpoints are not in the repository.

The test fixture needs no training and rebuilds byte for byte:

```bash
clarity_weights.py random small.pt --model model3.py --hid 12 --seed 3
clarity_weights.py export small.pt small.bin \
  --model model3.py --look 1 --drive 10 --passes 3
```
