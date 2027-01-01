# FT8/FT4 tool. Derived from WSJT-X (GPL-3.0); WSJT-X and its modes are Copyright (C)
# 2001-2026 by Joseph Taylor, K1JT, and other members of the WSJT Development Group.
# WSJT-X's full copyright notice: src/models/Ft8WsjtxCredit.h.
"""WSJT-X 3.0.2's FT8 decode filters in Python, for filters.py.

Written from WSJT-X's sources alone, without looking at AetherSDR's filters, so that the two can be compared. Each part
names the WSJT-X lines it follows:
  widgets/mainwindow.cpp   MainWindow::readFromStdout :6132-7338
  widgets/displaytext.cpp  "CQ only" :486-519
  Decoder/decodedtext.cpp  DecodedText
  logbook/AD1CCty.cpp      the cty.dat reader and lookup :200-420, 530-585
  logbook/WorkedBefore.cpp the ADIF reader and call_worked :222-330, 615-640
  logbook/logbook.cpp      LogBook::match :27-60
  Radio.cpp                effective_prefix, base_callsign :155-200

process_decode() says of one decode, for one set of settings:
  band     shown in Band Activity
  rx       shown in Rx Frequency
  dropped  discarded before either
  notes    where the line makes WSJT-X read something undefined
"""
import re

ASCII = re.ASCII


# ---------------------------------------------------------------- Qt helpers
def qmid(s, pos, n=-1):
    """QString::mid"""
    if pos < 0:
        pos = 0
    if n < 0:
        return s[pos:]
    return s[pos:pos + n]


def qleft(s, n):
    """QString::left (n < 0 -> whole string)"""
    return s if n < 0 else s[:n]


def qtoint(s):
    """QString::toInt(): whitespace is ignored, failure gives 0."""
    t = s.strip()
    if re.fullmatch(r'[+-]?\d+', t):
        return int(t)
    return 0


def ifind(hay, needle, start=0):
    """case-insensitive QString::indexOf"""
    return hay.lower().find(needle.lower(), start)


# ------------------------------------------------------------------- Radio.cpp
NON_PREFIX_SUFFIX = re.compile(r'\A([0-9AMPQR]|QRP|F[DF]|[AM]M|L[HT]|LGT)\Z')


def effective_prefix(callsign):  # Radio.cpp:175
    prefix = callsign
    slash = callsign.find('/')
    if slash >= 0:
        right_size = len(callsign) - slash - 1
        if right_size >= slash:
            prefix = callsign[:slash]
        else:
            prefix = callsign[slash + 1:]
            if NON_PREFIX_SUFFIX.search(prefix):
                prefix = callsign[:slash]
    return prefix.upper()


def base_callsign(callsign):  # Radio.cpp:155
    slash = callsign.find('/')
    if slash >= 0:
        right_size = len(callsign) - slash - 1
        if right_size >= slash:
            callsign = callsign[slash + 1:]
        else:
            callsign = callsign[:slash]
    return callsign.upper()


# ------------------------------------------------------------- DecodedText
# decodedtext.cpp:7-39 (QRegularExpression ExtendedPatternSyntaxOption)
TOKENS_RE = re.compile(r'''
^
  (?:(?P<dual>[A-Z0-9/]+)\sRR73;\s)? # dual reply DXpedition message
  (?:
    (?P<word1>
      (?:CQ|DE|QRZ)
      (?:\s?DX|\s
        (?:[A-Z]{1,4}|\d{3})  # directional CQ
      )
      | [A-Z0-9/]+            # DX call
      |\.{3}                  # unknown hash code
    )\s
  )
  (?:
    (?P<word2>[A-Z0-9/]+)      # DE call
    (?:\s
      (?P<word3>[-+A-Z0-9]+)   # report
      (?:\s
        (?P<word4>
          (?:
            OOO               # EME
            | (?!RR73)[A-R]{2}[0-9]{2} # grid square (not RR73)
            | 5[0-9]{5}       # EU VHF Contest report & serial
          )
        )
        (?:\s
          (?P<word5>[A-R]{2}[0-9]{2}[A-X]{2}) # EU VHF Contest grid locator
        )?
      )?
    )?
  )?
''', re.X | ASCII)

COLUMN_FREQ = 14
COLUMN_QSOTEXT = 22


class DecodedText:  # decodedtext.cpp:41-97
    def __init__(self, the_string):
        nb = the_string.find(' ')
        self.string_ = qleft(the_string, nb)
        clean = re.sub(r'^(.*?)(?:\?\s)?[aq][0-9].*$', r'\1', self.string_)
        self.padding_ = 2 if self.string_.find(' ') > 4 else 0
        self.message_ = qmid(self.string_, COLUMN_QSOTEXT + self.padding_).strip()
        if len(self.message_) >= 1:
            self.message_ = qmid(clean, COLUMN_QSOTEXT + self.padding_).strip()
            m37 = self.message_[:37]
            self.message_ = re.sub(r'[<>]', '', m37)
            i1 = self.message_.find('\r')
            if i1 > 0:
                self.message_ = self.message_[:i1 - 1]
            if re.search(r'^(CQ|QRZ)\s', self.message_):
                eom = self.message_.find(' ', 16)
                if eom < 16:
                    eom = len(self.message_) - 1
                self.message_ = self.message_[:eom + 1]

    def string(self):
        return self.string_

    def words(self):
        """messageWords() without its round trip through Fortran, which gives the
        same 73 / RR73 words for any message the decoder prints."""
        return self.message_.split()

    def frequency_offset(self):  # :155
        return qtoint(qmid(self.string_, COLUMN_FREQ + self.padding_, 4))

    def snr(self):  # :160
        i1 = self.string_.find(' ') + 1
        return qtoint(qmid(self.string_, i1, 3))

    def de_call_and_grid(self):  # :222
        msg = self.message_
        p = msg.find('; ')
        if p >= 0:
            msg = msg[p + 2:]
        m = TOKENS_RE.match(msg)
        call = (m.group('word2') or '') if m else ''
        grid = (m.group('word3') or '') if m else ''
        if grid == 'R':
            grid = (m.group('word4') or '') if m else ''
        return call, grid


# ------------------------------------------------------------------ AD1CCty
class Record:
    def __init__(self):
        self.continent = 'UN'
        self.CQ_zone = 0
        self.ITU_zone = 0
        self.entity_name = ''
        self.WAE_only = False
        self.primary_prefix = ''


class AD1CCty:
    """logbook/AD1CCty.cpp"""

    def __init__(self, path):
        self.entities = {}        # id -> dict
        self.by_primary = {}      # primary_prefix -> id  (hashed_unique)
        self.prefixes = {}        # key -> (prefix_text, exact, entity_id)  (ordered_unique)
        self._load(path)

    @staticmethod
    def _prefix_key(p):  # :133
        for i, ch in enumerate(p):
            if ch in '({[<~':
                return p[:i]
        return p

    def _load(self, path):  # :255-330 load_cty
        with open(path, encoding='utf-8', errors='replace') as f:
            text = f.read()
        lines = text.split('\n')
        if lines and lines[-1] == '':
            lines.pop()
        lines = [l.rstrip('\r') for l in lines]
        pos = 0
        entity_id = 0

        def at_end():
            return pos >= len(lines)

        while not at_end():
            entity_line = lines[pos]
            pos += 1
            if not at_end():
                parts = entity_line.split(':')
                if len(parts) >= 8:
                    primary = parts[7].strip()
                    wae = False
                    if primary.startswith('*'):
                        primary = primary[1:]
                        wae = True
                    entity_id += 1
                    ent = dict(id=entity_id, name=parts[0].strip(), wae=wae,
                               cq=int(parts[1].strip()), itu=int(parts[2].strip()),
                               continent=parts[3].strip(), primary=primary)
                    if primary not in self.by_primary:   # hashed_unique on primary prefix
                        self.entities[entity_id] = ent
                        self.by_primary[primary] = entity_id
                    detail = ''
                    while True:
                        line = lines[pos] if pos < len(lines) else ''
                        pos += 1
                        detail += line
                        if detail.endswith(';'):
                            break
                        if pos >= len(lines) + 1:
                            break
                    for prefix in detail[:-1].split(','):
                        prefix = prefix.strip()
                        exact = False
                        if prefix.startswith('='):
                            prefix = prefix[1:]
                            exact = True
                        key = self._prefix_key(prefix)
                        if key not in self.prefixes:      # ordered_unique: first wins
                            self.prefixes[key] = (prefix, exact, entity_id)

    @staticmethod
    def _override(s, lb, ub):  # :188
        pos = s.find(lb)
        if pos >= 0:
            end = s.find(ub, pos + 1)
            return s[pos + 1:end] if end >= 0 else s[pos + 1:]
        return None

    def _fixup(self, ptext, ent):  # :160
        r = Record()
        r.continent = ent['continent']
        r.CQ_zone = ent['cq']
        r.ITU_zone = ent['itu']
        r.entity_name = ent['name']
        r.WAE_only = ent['wae']
        r.primary_prefix = ent['primary']
        v = self._override(ptext, '(', ')')
        if v is not None:
            r.CQ_zone = qtoint(v)
        v = self._override(ptext, '[', ']')
        if v is not None:
            r.ITU_zone = qtoint(v)
        v = self._override(ptext, '{', '}')
        if v is not None:
            r.continent = v
        return r

    def _lookup_entity(self, call, entry):  # :145
        call = call.upper()
        if call.startswith('KG4') and len(call) != 5 and len(call) != 3:
            return self.entities[self.by_primary['K']]
        return self.entities[entry[2]]

    def lookup(self, call):  # :530
        exact_search = call.upper()
        if not (exact_search.endswith('/MM') or exact_search.endswith('/AM')):
            search_prefix = effective_prefix(exact_search)
            if search_prefix != exact_search:
                p = self.prefixes.get(exact_search)
                if p is not None and p[1]:
                    return self._fixup(p[0], self._lookup_entity(call, p))
            while len(search_prefix):
                p = self.prefixes.get(search_prefix)
                if p is not None:
                    e = self._lookup_entity(call, p)
                    if (not p[1]) or len(call) == len(search_prefix):
                        return self._fixup(p[0], e)
                search_prefix = search_prefix[:-1]
        return Record()


# ------------------------------------------------------------- WorkedBefore
class LoaderError(Exception):
    pass


def _extract_field(record, name):  # WorkedBefore.cpp:222
    idx = ifind(record, '<' + name + ':')
    if idx >= 0:
        closing = record.find('>', idx)
        fli = record.find(':', idx)
        dti = -1
        if fli >= 0:
            dti = record.find(':', fli + 1)
            if dti > closing:
                dti = -1
        else:
            raise LoaderError('Invalid ADIF field ' + name)
        if closing > idx and fli > idx and fli < closing:
            cnt = closing - fli - 1
            if dti >= 0:
                cnt -= 2
            flen = qtoint(qmid(record, fli + 1, cnt))
            if flen > 0:
                return qmid(record, closing + 1, flen)
        else:
            raise LoaderError('Malformed ADIF field ' + name)
    return ''


class WorkedBefore:
    def __init__(self, adif_path, cty):
        self.worked = []  # (call, grid, band, mode, country, continent, cq, itu)
        if adif_path:
            self._load(adif_path, cty)

    def _load(self, path, cty):  # :260-330
        with open(path, encoding='utf-8', errors='replace') as f:
            text = f.read()
        lines = text.split('\n')
        if lines and lines[-1] == '':
            lines.pop()
        lines = [l.rstrip('\r') for l in lines]
        pos = 0

        def at_end():
            return pos >= len(lines)

        def read_line():
            nonlocal pos
            if pos < len(lines):
                pos += 1
                return lines[pos - 1]
            return ''

        buffer = ''
        pre_read = False
        end_position = -1
        while True:
            buffer += read_line() + '\n'
            if buffer.startswith('<'):
                pre_read = True
            else:
                end_position = ifind(buffer, '<EOH>')
            if not (not at_end() and not pre_read and end_position < 0):
                break
        if not pre_read:
            if end_position < 0:
                raise LoaderError('Invalid ADIF header')
            buffer = buffer[end_position + 5:]
        while not at_end():
            end_position = ifind(buffer, '<EOR>')
            while True:
                if not at_end() and end_position < 0:
                    buffer += read_line() + '\n'
                end_position = ifind(buffer, '<EOR>')
                if not (end_position < 0 and not at_end()):
                    break
            if end_position >= 0:
                record = buffer[:end_position + 5].strip()
                nxt = buffer.find('<', end_position + 5)
                buffer = buffer[nxt:] if nxt >= 0 else ''
                record = record[record.find('<'):]
                call = _extract_field(record, 'CALL')
                if len(call):
                    ent = cty.lookup(call)
                    mode = _extract_field(record, 'MODE').upper()
                    if not len(mode) or mode == 'MFSK':
                        mode = _extract_field(record, 'SUBMODE').upper()
                    self.worked.append((call.upper(),
                                        _extract_field(record, 'GRIDSQUARE')[:4].upper(),
                                        _extract_field(record, 'BAND').upper(),
                                        mode, ent.entity_name, ent.continent,
                                        ent.CQ_zone, ent.ITU_zone))

    def call_worked(self, call, mode, band):  # :615
        call = call.upper()
        for w in self.worked:
            if w[0] != call:
                continue
            if mode and w[3] != mode.upper():
                continue
            if band and w[2] != band.upper():
                continue
            return True
        return False


def logbook_match(wb, call, mode, looked_up, highlight_by_mode, band):
    """LogBook::match (logbook.cpp:27); returns (callB4, undefined)."""
    if len(call) > 0:
        mode_to_check = mode if highlight_by_mode else ''
        return wb.call_worked(call, mode_to_check, band), False
    return False, True  # callB4 is left uninitialized by WSJT-X (logbook.cpp:29)


# ------------------------------------------------------------------ filters
DEFAULTS = {
    'my_call': 'K1ABC', 'rx_freq': 1500, 'band': '20m', 'mode': 'FT8',
    'pounce': False, 'auto': False, 'spec_op': 'NONE',
    'bypass': False, 'cq_only': False,
    'filters_for_word2': False, 'filters_wp_only': False,
    'always_pass': False, 'pass': [''] * 12,
    'blacklisted': False, 'blacklist': [''] * 12,
    'whitelisted': False, 'whitelist': [''] * 12,
    'hide_territory': [False] * 4, 'territory': [''] * 4,
    'hide_b4': False, 'hide_continents': [],
    'hide_ignored': False, 'hide_today': False,
    'two_days': False, 'highlight_73': True, 'highlight_by_mode': False,
    'reduce_false_decodes': False, 'ignore_list': '', 'tx_log': '',
    'today': '2026-12-11', 'yesterday': '2026-12-10', 'his_call': '',
    'multithread_ft8': False, 'ft8_decoder_start': 2, 'freq_nominal': 14074000,
    'no_a7_decodes': False, 'disk_data': False, 'allcall7': '',
}

# mainwindow.cpp:2766 etc (identical abbreviation chain in every copy)
_ABBREV = [("Islands", "Is."), ("Island", "Is."), ("North ", "N. "),
           ("Northern ", "N. "), ("South ", "S. "), ("East ", "E. "),
           ("Eastern ", "E. "), ("West ", "W. "), ("Western ", "W. "),
           ("Central ", "C. "), (" and ", " & "), ("Republic", "Rep."),
           ("United States of America", "U.S.A."), ("United States", "U.S.A."),
           ("Fed. Rep. of ", ""), ("French ", "Fr."), ("Asiatic", "AS"),
           ("European", "EU"), ("African", "AF")]


def _abbreviate(name):
    for a, b in _ABBREV:
        name = name.replace(a, b)
    return name


class Result:
    def __init__(self):
        self.band = False
        self.rx = False
        self.dropped = False
        self.notes = []



def process_decode(line, cfg, cty, wb, early_decodes=None):
    """One pass of the readFromStdout() loop body for one FT8 decode line."""
    c = dict(DEFAULTS)
    c.update(cfg)
    res = Result()
    filtered = False
    spec_none = (c['spec_op'] == 'NONE')
    bypass = c['bypass']
    early_decodes = early_decodes or []

    line_read = line.rstrip('\r\n')  # :6150 truncate before line ending
    message0 = line_read
    decodedtext0 = DecodedText(line_read)
    decodedtext = DecodedText(line_read.replace('TU; ', ''))
    snr = decodedtext.snr()

    # --- :6178-6182  a7 gate
    a7 = ('a7' in line_read)
    gate_a7 = ((c['no_a7_decodes'] and a7 and not c['disk_data']) or
               (a7 and not spec_none and not c['disk_data'] and
                not (' R ' in line_read or 'RR73' in line_read or 'CQ ' in line_read)))
    mt_early = c['multithread_ft8'] and c['ft8_decoder_start'] < 2
    # --- :6184-6195 FDR step 1
    gate_fdr1 = ((spec_none or mt_early) and (
        (c['mode'] == 'FT8' and (mt_early or c['freq_nominal'] > 45000000)
         and line_read[23:23 + 19] in early_decodes)
        or ((spec_none and snr < -12) and (
            '> <' in message0
            or re.search(r'(\w+)/P (\w+)/P ', message0, ASCII)
            or re.search(r'(\w+)/R (\w+)/R ', message0, ASCII)
            or ('/R ' in message0 and '?' in message0)
            or (';' in message0 and ' R ' in message0)))))
    # --- :6197-6218 FDR step 2
    m = message0
    t1 = ((('/P ' in m and ' R ' in m) or (';' in m and '/R ' in m)
           or (';' in m and '/P ' in m) or ('<...>' in m and ' R ' in m)
           or ('<...>' in m and '/P ' in m) or ('<...>' in m and ';' in m)
           or re.search(r'\w\w\w\w\w\w\w\w', m, ASCII)
           or re.search(r'\d\d\d \d\d\d', m, ASCII)
           or '3.' in m or '2.' in m) and snr < -15)
    t2 = (('/R ' in m or ' R ' in m) and snr < -18)
    t3 = ((('<...>' in m or ';' in m or '? a' in m or '/R ' in m or ' R ' in m
            or snr < -20) and ('3.' in m or '2.' in m)))
    gate_fdr2 = (spec_none and c['reduce_false_decodes'] and c['mode'] == 'FT8'
                 and (t1 or t2 or t3))
    if gate_a7 or gate_fdr1 or gate_fdr2:
        res.dropped = True
        return res

    # --- :6290-6350 Reduce false decodes, ALLCALL7 check (EXPERIMENTAL in WSJT-X)
    if (c['mode'] == 'FT8' and not c['multithread_ft8']
            and c['reduce_false_decodes'] and snr < -20):
        allcall = c['allcall7']
        not_in = False
        de_call, _g = decodedtext.de_call_and_grid()
        s = decodedtext.string()
        word = (qmid(s, 24).replace('<', '').replace('>', '').replace('/P', '')
                .replace('/R', '').replace('/QRP', '').replace('/5W', '')).split()
        if (de_call not in ('TNX', '73', 'GL', 'HNY', 'TU')
                and '/' not in de_call[:4] and '<...>' not in s
                and de_call not in allcall):
            not_in = True
        w0 = word[0] if word else ''
        if (w0 not in allcall and not (' CQ ' in s or 'TNX' in s or '...' in s
                                       or 'HNY' in s or 'QSY' in s or '73 ' in s
                                       or 'GL ' in s or 'PSE' in s or '/' in s
                                       or '<...>' in s)):
            not_in = True
        if not word:
            res.notes.append('undefined: word[0] on empty list mainwindow.cpp:6296')
        if not_in:
            de_call = (de_call.replace('<', '').replace('>', '').replace('/P', '')
                       .replace('/R', '').replace('/QRP', '').replace('/5W', ''))
            if (de_call not in ('TNX', '73', 'GL', 'HNY') and not (
                    re.search(r'\w\d\w', de_call[:3], ASCII)
                    or re.search(r'\d\w\d', de_call[:3], ASCII)
                    or re.search(r'\w\w\d', de_call[:3], ASCII)
                    or '/' in de_call[:4] or '<...>' in s)):
                filtered = True
            if (w0 not in ('CQ', 'TNX', '73 ', 'HNY', 'QSY', 'PSE') and not (
                    re.search(r'\w\d\w', w0[:3], ASCII)
                    or re.search(r'\d\w\d', w0[:3], ASCII)
                    or re.search(r'\w\w\d', w0[:3], ASCII)
                    or '/' in s or '<...>' in s)):
                filtered = True

    # --- :6444 Band Activity block (FT8, not Fox)
    text = decodedtext.string().replace('<', '').replace('>', '')

    # --- :6462-6470 Filtering
    tw = qmid(text, 24).split()
    pas = c['pass']
    bl = c['blacklist']
    wl = c['whitelist']
    wp_only = c['filters_wp_only']
    hide_spec = (c['spec_op'] in ('NONE', 'HOUND'))

    def run_logbook_filters():
        nonlocal filtered
        any_territory = any(c['hide_territory'])
        any_cont = len(c['hide_continents']) > 0
        if not (any_territory or c['hide_b4'] or any_cont):
            return
        de_call, de_grid = decodedtext.de_call_and_grid()
        looked_up = None
        if any_territory:
            looked_up = cty.lookup(de_call)
            country = _abbreviate(looked_up.entity_name)
            for i in range(4):
                if (c['hide_territory'][i] and c['territory'][i] in country
                        and c['territory'][i] != '' and not bypass):
                    filtered = True
        if c['hide_b4']:
            looked_up = cty.lookup(de_call)
            b4, undef = logbook_match(wb, de_call, c['mode'], looked_up,
                                      c['highlight_by_mode'], c['band'])
            if undef:
                res.notes.append('undefined: callB4onBand uninitialized (empty DE call) logbook.cpp:29')
            if b4 and not bypass:
                filtered = True
        if any_cont:
            looked_up = cty.lookup(de_call)
            continent = looked_up.continent
            if continent in c['hide_continents'] and not bypass:
                filtered = True

    def one_pass(test, key_for_list):
        """Pass / Black / White list evaluation shared by both branches.
        Returns False when WSJT-X executes `return` (line dropped)."""
        nonlocal filtered
        always = (spec_none and c['always_pass'] and any(
            test(pas[i]) and pas[i] != '' for i in range(12)))
        if not always:
            hit_black = (hide_spec and c['blacklisted'] and any(
                test(bl[i]) and bl[i] != '' for i in range(12)))
            hit_white = (hide_spec and c['whitelisted'] and not any(
                test(wl[i]) and wl[i] != '' for i in range(12)))
            if hit_black or (not hit_black and hit_white):
                if not bypass:
                    filtered = True
                if not (wp_only or bypass):
                    return False
            run_logbook_filters()
        return True

    if c['filters_for_word2']:
        if len(tw) < 2:
            text2 = '___'
        elif len(tw[1]) == 2 and re.search(r'\w\w', tw[1], ASCII):
            text2 = tw[2] if len(tw) > 2 else '___'
        else:
            if ';' in text:
                if len(tw) > 3:
                    text2 = tw[3]
                else:
                    text2 = '___'
                    res.notes.append('undefined: tw[3] out of range mainwindow.cpp:6500')
            else:
                text2 = tw[1]
        ok = one_pass(lambda k: text2.startswith(k), None)
    else:
        ok = one_pass(lambda k: k in text, None)
    if not ok:
        res.dropped = True
        return res

    # --- :6700-6790 hide callsigns
    if c['hide_ignored'] or c['hide_today']:
        de_call, de_grid = decodedtext.de_call_and_grid()
        if c['hide_ignored'] and not bypass and (de_call + ',') in c['ignore_list']:
            filtered = True
        today_rx = c['today'] + r',[0-9][0-9]:[0-9][0-9]:[0-9][0-9],' + de_call + ','
        yest_rx = c['yesterday'] + r',[0-9][0-9]:[0-9][0-9]:[0-9][0-9],' + de_call + ','
        in_today = bool(re.search(today_rx, c['tx_log'])) or (
            c['two_days'] and bool(re.search(yest_rx, c['tx_log'])))
        if c['hide_today'] and not bypass and in_today:
            filtered = True
    # --- :6870 show decodes if not filtered; displaytext.cpp:486 CQ only
    if (not filtered) or wp_only:
        is_73 = len([w for w in decodedtext0.words() if w in ('73', 'RR73')])
        s0 = decodedtext.string()
        cq_call = (' CQ ' in s0 or ' CQDX ' in s0 or ' QRZ ' in s0
                   or (is_73 and c['highlight_73']))
        # displayDecodedText is called with decodedtext1 (= decodedtext0)
        s1 = decodedtext0.string()
        is_73_1 = len([w for w in decodedtext0.words() if w in ('73', 'RR73')])
        cq_call = (' CQ ' in s1 or ' CQDX ' in s1 or ' QRZ ' in s1
                   or (is_73_1 and c['highlight_73']))
        res.band = (not c['cq_only']) or cq_call

    # --- :7240-7335 Right (Rx Frequency) window
    base = base_callsign(c['my_call'])
    audio_freq = decodedtext.frequency_offset()
    display_right = False
    parts = decodedtext.string().replace('<', '').replace('>', '').split()
    if len(parts) > 6:
        for_us = (base in parts[5]) or ('DE' == parts[5] and abs(c['rx_freq'] - audio_freq) <= 10)
        if base == c['my_call']:
            if base != parts[5]:
                for_us = False
        else:
            if c['my_call'] != parts[5]:
                for_us = False
        if for_us or abs(audio_freq - c['rx_freq']) <= 10:
            display_right = True
    if decodedtext0.string().replace('<', '').replace('>', '').find(
            base + ' ' + c['his_call']) >= 0:
        display_right = True
    res.rx = bool(display_right and not c['pounce'])

    return res
