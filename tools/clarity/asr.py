"""The public speech recognizers that judge the audio in training. They are not part of AetherSDR."""
import os, torch, torch.utils.checkpoint, torch.nn.functional as F, numpy as np, math
from transformers import WhisperForConditionalGeneration, WhisperProcessor, Wav2Vec2ForCTC, Wav2Vec2Processor
HC = os.environ.get('CLARITY_MODELS', 'hfcache').rstrip('/')+'/'   # one folder per recognizer, README.md names them
half = lambda w: torch.autocast(w.device.type, torch.bfloat16, enabled=w.device.type == 'cuda')   # inner layers only; features and losses stay float32
class Whisper:
    def __init__(s, name='openai/whisper-base.en'):
        s.m = WhisperForConditionalGeneration.from_pretrained(name).eval().requires_grad_(False); p = WhisperProcessor.from_pretrained(name)
        s.mel = torch.tensor(p.feature_extractor.mel_filters, dtype=torch.float32); s.mel = s.mel if s.mel.shape[0] == 80 else s.mel.T; s.tok = p.tokenizer; s.win = torch.hann_window(400)
        s.pre = [s.m.config.decoder_start_token_id, s.tok.convert_tokens_to_ids('<|notimestamps|>')]; s.eot = s.tok.eos_token_id
    def loss(s, w, txt):              # w: B,N 16 kHz -> per-clip mean token cross-entropy
        S = torch.stft(w, 400, 160, window=s.win.to(w.device), return_complex=True)[..., :-1].abs()**2; L = torch.log10(torch.clamp(s.mel.to(S.device)@S, min=1e-10))
        L = torch.maximum(L, L.amax((1, 2), keepdim=True)-8); L = (L+4)/4; T = L.shape[-1]//2*2; L = L[..., :T]
        with half(w): return s.rest(L, w, txt)
    def rest(s, L, w, txt):
        e = s.m.model.encoder
        h = F.gelu(e.conv2(F.gelu(e.conv1(L)))).transpose(1, 2); h = h+e.embed_positions.weight[:h.shape[1]]
        for l in e.layers: h = l(h, None); h = h[0] if isinstance(h, tuple) else h
        h = e.layer_norm(h); ids = [s.pre+s.tok(' '+t, add_special_tokens=False).input_ids+[s.eot] for t in txt]; n = max(map(len, ids))
        I = torch.full((len(ids), n), s.eot, device=w.device); Y = torch.full((len(ids), n-1), -100, device=w.device)
        for i, d in enumerate(ids): I[i, :len(d)] = torch.tensor(d); Y[i, 1:len(d)-1] = torch.tensor(d[2:])
        o = s.m.proj_out(s.m.model.decoder(input_ids=I[:, :-1], encoder_hidden_states=h).last_hidden_state)
        l = F.cross_entropy(o.float().transpose(1, 2), Y, ignore_index=-100, reduction='none'); return l.sum(1)/(Y >= 0).sum(1)
class W2V:
    chunk = 3                         # clips at a time, recomputed on backward: the conv front end is huge
    def __init__(s, name='facebook/wav2vec2-base-960h'):
        s.m = Wav2Vec2ForCTC.from_pretrained(name).eval().requires_grad_(False); s.v = Wav2Vec2Processor.from_pretrained(name).tokenizer.get_vocab()
    def loss(s, w, txt):
        w = (w-w.mean(1, keepdim=True))/(w.std(1, keepdim=True)+1e-5); 
        f = lambda v: s.m(v).logits
        with half(w): o = torch.cat([torch.utils.checkpoint.checkpoint(f, v, use_reentrant=False) if w.requires_grad else f(v) for v in w.split(s.chunk)])
        lp = F.log_softmax(o.float(), -1).transpose(0, 1)
        y = [torch.tensor([s.v['|' if c == ' ' else c.upper()] for c in t if c == ' ' or c.upper() in s.v]) for t in txt]; n = torch.tensor([len(v) for v in y])
        return F.ctc_loss(lp.cpu() if False else lp, torch.cat(y).to(lp.device), torch.full((len(y),), lp.shape[0], device=lp.device), n.to(lp.device), reduction='none', zero_infinity=True)/n.to(lp.device)
class Moon:
    def __init__(s, name=HC+'moon'):
        from transformers import MoonshineForConditionalGeneration, AutoTokenizer
        s.m = MoonshineForConditionalGeneration.from_pretrained(name).eval().requires_grad_(False); s.tok = AutoTokenizer.from_pretrained(name); c = s.m.config; s.bos = c.decoder_start_token_id; s.eot = c.eos_token_id
    def loss(s, w, txt):
        ids = [[s.bos]+s.tok(t, add_special_tokens=False).input_ids+[s.eot] for t in txt]; n = max(map(len, ids)); I = torch.full((len(ids), n), s.eot, device=w.device); Y = torch.full((len(ids), n-1), -100, device=w.device)
        for i, d in enumerate(ids): I[i, :len(d)] = torch.tensor(d); Y[i, :len(d)-2] = torch.tensor(d[1:-1])
        with half(w): o = s.m(input_values=w, decoder_input_ids=I[:, :-1], use_cache=False).logits.float()
        l = F.cross_entropy(o.transpose(1, 2), Y, ignore_index=-100, reduction='none'); return l.sum(1)/(Y >= 0).sum(1)
class Swbd(W2V):
    def __init__(s): s.m = Wav2Vec2ForCTC.from_pretrained(HC+'swbd').eval().requires_grad_(False); s.v = __import__('json').load(open(HC+'swbd/vocab.json'))
class WTiny(Whisper):
    def __init__(s): super().__init__(HC+'wtiny')
class MTiny(Moon):
    def __init__(s): super().__init__(HC+'mtiny')
