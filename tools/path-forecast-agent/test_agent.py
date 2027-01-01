#!/usr/bin/env python3
"""Runs the host build of AetherForecast against a made-up radio and live feed.

    python3 -I test_agent.py OUT/aether-forecast-host [test name ...]
"""
import json
import os
import pathlib
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
import zlib

BINARY = None
ALLOWED = {'info', 'sub tx all', 'sub slice all', 'sub gps all'}


def wait_for(check, seconds=12, what='condition'):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = check()
        if value:
            return value
        time.sleep(0.05)
    raise AssertionError(f'timed out waiting for {what}')


class Server:
    def __init__(self):
        self.listener = socket.create_server(('127.0.0.1', 0))
        self.port = self.listener.getsockname()[1]
        self.peers = []
        self.count = 0
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            try:
                s, _ = self.listener.accept()
            except OSError:
                return
            self.count += 1
            self.peers.append(s)
            threading.Thread(target=self.guarded, args=(s,), daemon=True).start()

    def guarded(self, s):
        try:
            self.talk(s)
        except OSError:
            pass  # the agent hung up, as some tests make it do
        if s in self.peers:
            self.peers.remove(s)

    def drop(self):
        for s in list(self.peers):
            s.shutdown(socket.SHUT_RDWR)

    def close(self):
        self.listener.close()
        for s in list(self.peers):
            s.close()


class Radio(Server):
    """Port 4992 is fixed in the program, so each test has an address of its own."""
    next_address = 2

    def __init__(self, call='Q0AAA'):
        self.call = call
        self.commands = []
        Radio.next_address += 1
        self.address = f'127.0.{os.getpid() % 200 + 1}.{Radio.next_address}'
        self.listener = socket.create_server((self.address, 4992))
        self.port = 4992
        self.peers, self.count = [], 0
        threading.Thread(target=self.run, daemon=True).start()

    def talk(self, s):
        s.sendall(b'V1.4.0.0\nH12345678\n')
        for line in s.makefile('r'):
            seq, command = line[1:].strip().split('|', 1)
            self.commands.append(command)
            body = f'model="FLEX-8600",callsign="{self.call}",name="Q"' if command == 'info' else ''
            s.sendall(f'R{seq}|0|{body}\n'.encode())
            if command == 'sub gps all':
                s.sendall(b'S12345678|gps lat=1.0#lon=2.0#grid=JJ11aa#status=Fine Lock\n')

    def say(self, *lines):
        for s in self.peers:
            s.sendall(''.join(f'S0|{x}\n' for x in lines).encode())


class Feed(Server):
    def __init__(self):
        self.topics, self.pings = [], 0
        super().__init__()

    def talk(self, s):
        f = s.makefile('rb')
        while True:
            kind = f.read(1)
            if not kind:
                return
            size, shift = 0, 0
            while True:
                b = f.read(1)[0]
                size |= (b & 127) << shift
                shift += 7
                if not b & 128:
                    break
            body = f.read(size)
            if kind[0] == 0x10:
                assert body[:8] == b'\x00\x04MQTT\x04\x02', body
                s.sendall(b'\x20\x02\x00\x00')
            elif kind[0] == 0x82:
                n = int.from_bytes(body[2:4], 'big')
                self.topics.append(body[4:4 + n].decode())
                s.sendall(b'\x90\x03' + body[:2] + b'\x00')
            elif kind[0] == 0xC0:
                self.pings += 1
                s.sendall(b'\xd0\x00')

    @staticmethod
    def packet(payload, topic=b'pskr/filter/v2/x'):
        body = len(topic).to_bytes(2, 'big') + topic + payload
        n, size = len(body), b''
        while True:
            size += bytes([n & 127 | (128 if n > 127 else 0)])
            n >>= 7
            if not n:
                return b'\x30' + size + body

    def spot(self, **over):
        v = dict(sq=1, f=14074500, md='FT8', rp=-10, t=int(time.time()), sc='Q0AAA', sl='JJ11', rc='Q1BBB',
                 rl='FN31pr', sa=1, ra=2, b='20m')
        v.update(over)
        return self.packet(json.dumps(v).encode())

    def send(self, data):
        for s in self.peers:
            s.sendall(data)


class Agent:
    def __init__(self, radio, feed, folder=None):
        self.radio, self.feed = radio, feed
        self.folder = folder or pathlib.Path(tempfile.mkdtemp(prefix='af-test-'))
        self.state = self.folder / 'aether-forecast-state'
        if not (self.folder / 'aether-forecast').exists():
            shutil.copy(BINARY, self.folder / 'aether-forecast')
        self.token = None
        self.start()

    def start(self):
        with socket.create_server(('127.0.0.1', 0)) as s:
            self.port = s.getsockname()[1]
        env = dict(AETHER_FORECAST_RADIO=self.radio.address, AETHER_FORECAST_FEED='127.0.0.1',
                   AETHER_FORECAST_FEED_PORT=str(self.feed.port), AETHER_FORECAST_PORT=str(self.port),
                   AETHER_FORECAST_SAVE_EVERY='1', AETHER_FORECAST_OFFLINE='1')
        self.log = open(self.folder / 'log', 'ab')
        self.process = subprocess.Popen([str(self.folder / 'aether-forecast')], env=env, stderr=self.log)
        wait_for(self.up, what='the web server')

    def up(self):
        try:
            return self.get('/v1/status')
        except (urllib.error.URLError, ConnectionError):
            assert self.process.poll() is None, (self.folder / 'log').read_text()

    def stop(self, how=signal.SIGTERM):
        self.process.send_signal(how)
        code = self.process.wait(8)
        self.log.close()
        return code

    def call(self, method, path, body=None, headers=None, raw=False):
        head = {'Content-Type': 'application/json'}
        if self.token:
            head['Authorization'] = 'Bearer ' + self.token
        head.update(headers or {})
        head = {k: v for k, v in head.items() if v is not None}
        data = body.encode() if isinstance(body, str) else body
        request = urllib.request.Request(f'http://127.0.0.1:{self.port}{path}', data, head, method=method)
        with urllib.request.urlopen(request, timeout=8) as r:
            text = r.read().decode()
            return text if raw else json.loads(text)

    def get(self, path):
        return self.call('GET', path)

    def refused(self, *args, **kw):
        try:
            self.call(*args, **kw)
        except urllib.error.HTTPError as e:
            return e.code
        raise AssertionError('was not refused')

    def set(self, **settings):
        answer = self.call('POST', '/v1/config', json.dumps(settings))
        self.token = answer.get('admin_token', self.token)
        return answer

    def rows(self):
        text = self.call('GET', '/v1/history', raw=True)
        return [line.split('\t') for line in text.splitlines()]

    def reports(self):
        return [r for r in self.rows() if r[0] == 'R']

    def covered(self, kind):
        return [r for r in self.rows() if r[0] == 'C' and r[2] == str(kind)]


def line(*fields):
    text = '\t'.join(str(f) for f in fields)
    return f'{text}\t{zlib.crc32(text.encode()):08x}\n'


class Tests(unittest.TestCase):
    def setUp(self):
        self.radio, self.feed = Radio(), Feed()
        self.agent = Agent(self.radio, self.feed)
        self.addCleanup(self.finish)

    def finish(self):
        if self.agent.process.poll() is None:
            self.agent.stop(signal.SIGKILL)
        self.radio.close()
        self.feed.close()
        shutil.rmtree(self.agent.folder)

    def collect(self):
        wait_for(lambda: self.agent.get('/v1/status')['callsign'] == 'Q0AAA', what='the callsign')
        self.agent.set(collect=True)
        wait_for(lambda: self.agent.get('/v1/status')['feed']['connected'], what='the feed')

    def test_only_listens(self):
        self.collect()
        self.radio.say('interlock tx_client_handle=0x1 state=TRANSMITTING')
        time.sleep(1)
        self.assertEqual(set(self.radio.commands), ALLOWED)

    def test_off_until_turned_on(self):
        wait_for(lambda: self.agent.get('/v1/status')['radio']['connected'], what='the radio')
        time.sleep(2.5)
        self.assertEqual(self.feed.count, 0)
        self.assertFalse(self.agent.get('/v1/status')['collect'])
        self.agent.set(power_dbm=40)
        self.assertEqual(self.agent.rows(), [])

    def test_settings(self):
        a = self.agent
        self.assertFalse(a.get('/v1/config')['claimed'])
        self.assertEqual(a.refused('GET', '/v1/history'), 401)
        self.assertEqual(a.refused('POST', '/v1/history/delete', '{}'), 401)
        body = json.dumps(dict(power_dbm=30))
        self.assertEqual(a.refused('POST', '/v1/config', body, {'Origin': 'http://elsewhere.example'}), 403)
        self.assertEqual(a.refused('POST', '/v1/config', body, {'Content-Type': 'text/plain'}), 415)
        self.assertEqual(a.refused('POST', '/v1/config', body, {'Host': 'elsewhere.example'}), 403)
        self.assertFalse(a.get('/v1/config')['claimed'])
        self.assertEqual(a.refused('GET', '/v1/activity'), 401)
        for path in ('/v1/status', '/v1/config', '/v1/activity'):  # another site's name, pointed at the radio
            for host in ('elsewhere.example', 'elsewhere.example:48998', 'ts.net.elsewhere.example', 'xts.net'):
                self.assertEqual(a.refused('GET', path, headers={'Host': host}), 403, host)
        for host in ('192.168.1.5:48998', '[fe80::1]:48998', 'localhost', 'radio', 'Radio.Local:48998', 'radio.tail1.ts.net.'):
            self.assertIn('config', a.call('GET', '/v1/config', headers={'Host': host}), host)
        for bad in ('', '[]', '{', '{"power_dbm":61}', '{"power_dbm":"30"}', '{"power_dbm":1.5}', '{"collect":1}',
                    '{"callsign":"A|B"}', '{"callsign":"QQQ"}', '{"grid":"ZZ00"}', '{"other":1}', '{"power_dbm":30}x',
                    '{"grid":{"a":1}}'):
            self.assertEqual(a.refused('POST', '/v1/config', bad), 400, bad)
        answer = a.set(callsign='q0zz/p', grid='FN31pr', power_dbm=30)
        self.assertEqual(len(answer['admin_token']), 32)
        self.assertEqual(answer['config'], dict(callsign='Q0ZZ/P', grid='FN31pr', power_dbm=30, collect=False))
        for token in (None, 'Bearer ', 'Bearer ' + '0' * 32, 'Bearer ' + a.token[:-1]):
            self.assertEqual(a.refused('POST', '/v1/config', body, {'Authorization': token}), 401)
        self.assertEqual(a.refused('POST', '/v1/config', '{"callsign":"' + 'A' * 9000 + '"}'), 413)
        a.stop()
        a.start()
        self.assertEqual(a.get('/v1/config'), dict(config=answer['config'], claimed=True))
        self.assertEqual(a.set()['config'], answer['config'])  # nothing changed
        self.assertNotIn('admin_token', a.set(callsign='', grid=''))
        self.assertEqual(a.get('/v1/status')['grid'], 'JJ11aa')

    def test_reports(self):
        self.collect()
        now = int(time.time())
        first = (now - 7200) // 3600 * 3600 + 600
        good = b''.join([
            self.feed.spot(t=first, rp=-10), self.feed.spot(t=first, rp=-10),       # twice
            self.feed.spot(t=first + 60, rp=-3, rl='FN31'),                         # a better signal
            self.feed.spot(t=first, md='FT4'), self.feed.spot(t=first, rc='Q2CCC', rp=None, f=7074000)])
        bad = b''.join([
            self.feed.spot(sc='Q9XYZ'), self.feed.spot(rc='Q0AAA'), self.feed.spot(rl=''), self.feed.spot(rl='ZZ99'),
            self.feed.spot(f=144174000), self.feed.spot(t=now + 7200), self.feed.spot(t=now - 40 * 86400),
            self.feed.spot(rc='A\tB\nC'), self.feed.spot(t='x'), self.feed.spot(t=1e300),
            self.feed.packet(b'not json'), self.feed.packet(b'{"sc":"Q0AAA"'), self.feed.packet(b''),
            self.feed.packet(b'{"a":' + b'[' * 5000 + b'}')])
        data = bad + good
        for i in range(0, len(data), 997):  # in pieces
            self.feed.send(data[i:i + 997])
        wait_for(lambda: len(self.agent.reports()) == 3, what='three reports')
        # Columns: R hour band own far mode minutes snr locator crc
        rows = {(r[4], r[5]): r for r in self.agent.reports()}
        ft8 = [r for r in self.agent.reports() if r[4:6] == ['Q1BBB', 'FT8']]
        self.assertEqual({r[8] for r in ft8}, {'FN31PR'})
        self.assertEqual(max(int(r[7]) for r in ft8), -3)
        self.assertEqual(sum(bin(int(r[6], 16)).count('1') for r in ft8), 2)
        self.assertEqual(rows['Q2CCC', 'FT8'][2], '40')
        self.assertEqual(rows['Q2CCC', 'FT8'][7], '-')
        status = wait_for(lambda: (s := self.agent.get('/v1/status'))['history']['stations'] == 2 and s, what='the count')
        self.assertEqual(status['feed']['last_report'], first + 60)
        hours = self.agent.get('/v1/activity?hours=24')['hours']
        self.assertEqual(sum(h['stations'] for h in hours if h['band'] == 20), len(ft8))

    def test_feed_comes_back(self):
        self.collect()
        self.assertEqual(self.feed.topics, ['pskr/filter/v2/+/+/Q0AAA/#'])
        self.feed.drop()
        wait_for(lambda: self.feed.count == 2, 15, 'a second connection')
        self.agent.set(callsign='Q0AAA/P')
        wait_for(lambda: self.feed.topics[-1] == 'pskr/filter/v2/+/+/Q0AAA.P/#', 15, 'the new topic')
        self.feed.send(self.feed.spot(sc='Q0AAA') + self.feed.spot(sc='Q0AAA/P'))
        wait_for(lambda: self.agent.reports(), what='a report')
        self.assertEqual([r[3] for r in self.agent.reports()], ['Q0AAA/P'])
        self.agent.set(collect=False)
        wait_for(lambda: not self.feed.peers, what='the feed to close')

    def test_transmissions(self):
        self.collect()
        self.radio.say('slice 0 in_use=1 client_handle=0x000000AA RF_frequency=7.074000 mode=DIGU tx=1',
                       'slice 1 in_use=1 client_handle=0x000000BB RF_frequency=21.074000 mode=USB tx=1',
                       'interlock band 20 tx_enabled=1', 'interlock tx_client_handle=0x000000BB state=PTT_REQUESTED')
        time.sleep(0.5)
        self.assertEqual(self.agent.covered(1), [])
        self.radio.say('interlock state=TRANSMITTING source=SW')
        wait_for(lambda: self.agent.covered(1), what='a transmission')
        radio = self.agent.get('/v1/status')['radio']
        self.assertEqual(radio, dict(connected=True, transmitting=True, band=15, mode='USB'))
        self.assertEqual({(r[3], r[5]) for r in self.agent.covered(1)}, {('15', 'USB')})
        self.radio.say('interlock state=UNKEY_REQUESTED', 'interlock state=READY tx_client_handle=0x000000AA')
        wait_for(lambda: not self.agent.get('/v1/status')['radio']['transmitting'], what='the end')
        self.radio.say('transmit tune=1', 'interlock state=TRANSMITTING')
        time.sleep(6)
        self.assertEqual({r[3] for r in self.agent.covered(1)}, {'15'})  # tuning is not a transmission
        self.radio.say('interlock state=READY', 'transmit tune=0', 'slice 0 in_use=0', 'slice 1 in_use=0',
                       'interlock state=TRANSMITTING')
        wait_for(lambda: {r[3] for r in self.agent.covered(1)} == {'15', '0'}, what='an unknown band')
        self.assertTrue(self.agent.covered(0) and self.agent.covered(2))
        self.radio.drop()
        wait_for(lambda: self.radio.count == 2, what='the radio connection to come back')
        self.assertFalse(self.agent.get('/v1/status')['radio']['transmitting'])

    def test_history_survives(self):
        self.collect()
        self.feed.send(self.feed.spot())
        wait_for(self.agent.reports, what='a report')
        self.assertEqual(self.agent.stop(), 0)
        saved = (self.agent.state / 'history.tsv').read_text()
        self.assertIn('Q1BBB', saved)
        self.agent.start()
        self.assertEqual(self.agent.reports()[0][4], 'Q1BBB')
        wait_for(lambda: self.agent.get('/v1/status')['feed']['connected'], what='the feed')
        self.feed.send(self.feed.spot(rc='Q3DDD'))
        wait_for(lambda: 'Q3DDD' in (self.agent.state / 'history.tsv').read_text(), 15, 'the save')
        self.agent.stop(signal.SIGKILL)  # the radio lost power, half a line was written
        with open(self.agent.state / 'history.tsv', 'a') as f:
            f.write('R\t1\t20\tQ0')
        self.agent.start()
        self.assertEqual({r[4] for r in self.agent.reports()}, {'Q1BBB', 'Q3DDD'})
        self.assertEqual(self.agent.get('/v1/status')['history']['damaged_lines'], 1)
        self.agent.stop()
        self.agent.start()
        self.assertEqual(self.agent.get('/v1/status')['history']['damaged_lines'], 0)
        self.assertEqual({r[4] for r in self.agent.reports()}, {'Q1BBB', 'Q3DDD'})

    def test_delete_and_restore(self):
        a = self.agent
        self.collect()
        self.feed.send(self.feed.spot())
        wait_for(a.reports, what='a report')
        file = a.state / 'history.tsv'
        wait_for(lambda: file.exists() and 'Q1BBB' in file.read_text(), 15, 'the save')
        copy = a.call('GET', '/v1/history', raw=True)
        a.call('POST', '/v1/history/delete', '{}')
        self.assertEqual(a.reports(), [])
        a.stop()
        self.assertNotIn('Q1BBB', (a.state / 'history.tsv').read_text() if (a.state / 'history.tsv').exists() else '')
        a.start()
        self.assertEqual(a.reports(), [])
        hour = int(time.time()) // 3600
        text = {'Content-Type': 'text/plain'}
        answer = a.call('POST', '/v1/history', copy + 'garbage\n' + line('R', hour, 20, 'Q0AAA', 'Q4', 'FT8', 1, -5, 'FN31')
                        + line('R', 5, 20, 'Q0AAA', 'Q4EEE', 'FT8', 1, -5, 'FN31'), text)
        self.assertEqual(answer, dict(reports=1, damaged_lines=2))
        self.assertEqual(a.call('POST', '/v1/history', copy, text)['reports'], 1)  # again changes nothing
        a.stop(signal.SIGKILL)
        a.start()
        self.assertEqual(a.reports()[0][4], 'Q1BBB')
        big = ''.join(line('R', hour - i % 600, 20, 'Q0AAA', f'Q{i % 60000:05d}X', 'FT8', 1, -5, 'FN31')
                      for i in range(60000))
        self.assertEqual(a.call('POST', '/v1/history', big, text)['reports'], 60001)
        self.assertGreater(len(a.rows()), 60000)

    def test_expired_rows_leave_the_file(self):
        a = self.agent
        self.collect()
        file = a.state / 'history.tsv'
        hour = int(time.time()) // 3600
        for old in (line('R', hour - 31 * 24, 20, 'Q0AAA', 'Q4OLD', 'FT8', 1, -5, 'FN31'),
                    line('C', hour - 31 * 24, 1, 20, 'Q0AAA', 'FT8', 1)):
            a.stop()
            with open(file, 'a') as f:
                f.write(old + line('R', hour - 1, 20, 'Q0AAA', 'Q5NEW', 'FT8', 1, -5, 'FN31'))
            a.start()
            wait_for(lambda: old not in file.read_text(), what='the old row to go')
            self.assertIn('Q5NEW', file.read_text())
            self.assertEqual(a.get('/v1/status')['history']['damaged_lines'], 0)

    def test_another_callsign(self):
        a = self.agent
        self.collect()
        self.feed.send(self.feed.spot())
        history = lambda: a.get('/v1/status')['history']
        wait_for(lambda: history()['reports'] == 1, what='a report')
        self.assertEqual(sum(h['stations'] for h in a.get('/v1/activity?hours=672')['hours']), 1)
        a.set(callsign='Q2CCC')
        status = a.get('/v1/status')
        self.assertEqual([status['history'][k] for k in ('reports', 'stations', 'last_hour', 'saved')], [0, 0, 0, 1])
        self.assertEqual((status['feed']['reports'], status['feed']['last_report']), (0, 0))
        self.assertEqual(a.get('/v1/activity?hours=672'), dict(hours=[]))
        a.set(callsign='')
        self.assertEqual(history()['reports'], 1)

    def test_full_history_is_not_rewritten_each_time(self):
        a = self.agent
        self.collect()
        a.stop()
        hour = int(time.time()) // 3600
        file = a.state / 'history.tsv'
        with open(file, 'w') as f:
            f.writelines(line('R', hour - 1 - i // 1000, 20, 'Q0AAA', f'Q{i % 1000:05d}X', 'FT8', 1, -5, 'FN31')
                         for i in range(200000))
        a.start()
        count = lambda: a.get('/v1/status')['history']['reports']
        self.assertEqual(count(), 200000)
        wait_for(lambda: a.get('/v1/status')['feed']['connected'], what='the feed')
        before = file.stat().st_ino
        self.feed.send(self.feed.spot())
        wait_for(lambda: file.stat().st_ino != before, 20, 'the rewrite')
        wait_for(lambda: count() == 190001, what='the new count')
        before = file.stat()
        self.feed.send(self.feed.spot(rc='Q3DDD'))
        wait_for(lambda: file.stat().st_size > before.st_size, 20, 'the save')
        self.assertEqual(file.stat().st_ino, before.st_ino)  # added to, not written again

    def test_history_that_cannot_be_read(self):
        a = self.agent
        self.collect()
        a.stop()
        (a.state / 'history.tsv').unlink(missing_ok=True)
        (a.state / 'history.tsv').mkdir()
        a.start()
        self.assertTrue(a.get('/v1/status')['history']['save_failed'])
        self.assertTrue((a.state / 'history.tsv').is_dir())

    def test_forecast(self):
        a = self.agent
        state = lambda: a.get('/v1/status')['forecast']
        if state()['state'] == 'none':
            self.assertEqual(a.refused('GET', '/v1/map?band=20&hour=1'), 503)
            self.skipTest('built without weights')
        a.set(collect=False)
        first = wait_for(lambda: (f := state())['state'] == 'ready' and f, 60, 'a forecast without reports')
        self.assertEqual(first['receivers'], 0)
        hour = first['issue_hour']
        self.assertEqual(hour, int(time.time()) // 3600)
        empty = a.get(f'/v1/map?band=20&hour={hour + 5}')
        self.assertEqual((empty['columns'], empty['rows'], len(empty['chance'])), (90, 36, 3240))
        self.assertTrue(all(0 <= c <= 100 for c in empty['chance']))
        # Heard in Japan on 20 m at this hour of the day, every day.
        rows = ''.join(line('R', hour - 24 * d + h, 20, 'Q0AAA', f'Q{i}JPN', 'FT8', 'ff', -5, 'PM95')
                       for d in range(1, 21) for h in range(-1, 2) for i in range(1, 6))
        a.call('POST', '/v1/history', rows, {'Content-Type': 'text/plain'})
        known = wait_for(lambda: (f := state())['receivers'] == 5 and f['state'] == 'ready' and f, 60, 'the new forecast')
        self.assertEqual(known['problem'], '')
        self.assertNotEqual(known['id'], first['id'])
        place = a.get('/v1/place?lat=35.5&lon=139')
        self.assertEqual((place['receivers'], place['first_hour'], place['bands']),
                         (5, known['issue_hour'] + 1, [80, 60, 40, 30, 20, 17, 15, 12, 10]))
        self.assertEqual([len(b) for b in place['chance']], [24] * 9)
        self.assertGreater(place['chance'][4][23], 60)
        self.assertGreater(place['chance'][4][23], place['chance'][0][23])
        now = known['issue_hour']
        cell = a.get(f'/v1/map?band=20&hour={now + 24}')
        self.assertGreaterEqual(max(cell['chance']), 60)  # whole percents
        self.assertEqual(cell, a.get(f'/v1/map?band=20&hour={now + 24}'))
        for bad in (f'band=21&hour={now}', f'band=20&hour={now - 1}', f'band=20&hour={now + 49}', 'band=20', 'band=x&hour=1',
                    'hour=nan&band=20', 'band=1e300&hour=1'):
            self.assertEqual(a.refused('GET', '/v1/map?' + bad), 400, bad)
        for bad in ('lat=91&lon=0', 'lat=1', 'lat=0&lon=181', 'lat=inf&lon=0', ''):
            self.assertEqual(a.refused('GET', '/v1/place?' + bad), 400, bad)
        self.assertIsNone(a.get('/v1/place?lat=1.1&lon=2.1')['chance'])
        a.set(callsign='Q0ZZZ')  # another station's reports are not this one's
        wait_for(lambda: state()['state'] == 'ready' and state()['receivers'] == 0, 60, 'the forecast of another call')
        a.call('POST', '/v1/history/delete', '{}')
        a.set(callsign='')
        wait_for(lambda: state()['state'] == 'ready' and state()['receivers'] == 0, 60, 'a forecast after deleting')

    def test_no_station(self):
        self.agent.stop()
        self.radio.call = ''
        shutil.rmtree(self.agent.state)
        self.agent.start()
        time.sleep(3)
        self.assertIn(self.agent.get('/v1/status')['forecast']['state'], ('no_station', 'none'))
        self.assertEqual(self.agent.refused('GET', '/v1/map?band=20&hour=1'), 503)

    def test_odd_requests(self):
        for data in (b'', b'\r\n\r\n', b'GET', b'GET / HTTP/1.0\r\n\r\n', b'POST /v1/config HTTP/1.0\r\nContent-Length: -1\r\n\r\n',
                     b'GET /' + b'a' * 30000, b'\x00\xff' * 400 + b'\r\n\r\n', b'DELETE / HTTP/1.0\r\n\r\n',
                     b'GET /v1/activity?hours=-99999999999999999999 HTTP/1.0\r\n\r\n',
                     b'POST /v1/history HTTP/1.0\r\nContent-Type: text/plain\r\nContent-Length: 9000000\r\n\r\n'):
            with socket.create_connection(('127.0.0.1', self.agent.port), 8) as s:
                s.sendall(data)
                s.shutdown(socket.SHUT_WR)
                try:
                    while s.recv(65536):
                        pass
                except ConnectionResetError:
                    pass  # as good an answer to these as any
        held = [socket.create_connection(('127.0.0.1', self.agent.port), 8) for _ in range(30)]
        for s in held:
            s.close()
        wait_for(self.agent.up, what='the web server')
        self.assertIn('<', self.agent.call('GET', '/', raw=True))


if __name__ == '__main__':
    BINARY = pathlib.Path(sys.argv.pop(1)).resolve()
    unittest.main(verbosity=2)
