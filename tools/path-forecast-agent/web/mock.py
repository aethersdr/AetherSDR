#!/usr/bin/env python3
"""A stand-in for the AetherForecast container, to test web/index.html.

    python3 mock.py [--port 48998] [--state ready]

Everything in it is made up. It listens on 127.0.0.1 only. Open
/mock/<state> in a browser to switch to another state; /mock lists them.
In every state that is claimed, the admin token is "mock-token".
"""
import argparse
import json
import math
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

TOKEN = "mock-token"
BANDS = [80, 60, 40, 30, 20, 17, 15, 12, 10]
POLICY = ("default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
          "connect-src 'self'; img-src data: blob:; base-uri 'none'; form-action 'none'")
STATION = (0.02, 0.04)  # JJ00aa, open sea
# Where somebody listens: latitude, longitude, best band, best hour, percent.
SPOTS = [(36, 138, 15, 8, 58), (50, 10, 20, 17, 74), (40, -77, 17, 19, 43),
         (-33, 150, 30, 20, 27), (-23, -47, 10, 14, 66)]
STATES = {
    "ready": "all is well",
    "unclaimed": "nobody has saved a setting yet",
    "calculating": "the first forecast is being made",
    "no_station": "neither the radio nor the settings have a grid",
    "failed": "the forecast failed, with markup in the reason",
    "none": "a build without the trained weights",
    "collecting_off": "the history is off",
    "no_reports": "collecting, but nothing saved yet",
    "solar_missing": "no solar values",
    "storm": "K index 6",
    "save_failed": "the history could not be written, and lines are damaged",
    "disconnected": "neither the radio nor the live feed is connected",
    "clock": "the radio's clock is not set",
    "markup": "HTML in every text",
    "unauthorized": "claimed, and every token is refused",
    "broken": "every API request answers 500",
}
EVIL = '<img src=x onerror="document.title=\'broken in\'"><b>bold</b>'


def hour_now():
    return int(time.time() // 3600)


def km(a, b):
    la, lo, lb, lp = map(math.radians, (*a, *b))
    c = math.sin(la) * math.sin(lb) + math.cos(la) * math.cos(lb) * math.cos(lo - lp)
    return 6371 * math.acos(max(-1.0, min(1.0, c)))


def chance(lat, lon, band, hour):
    """Percent. The map and the table use this one function, so they agree."""
    if km(STATION, (lat, lon)) <= 500:
        return 0.0
    best = 0.0
    for slat, slon, sband, shour, top in SPOTS:
        hours = abs((hour % 24 - shour + 12) % 24 - 12)
        bands = abs(BANDS.index(band) - BANDS.index(sband))
        near = km((slat, slon), (lat, lon)) / 1800
        best = max(best, top * math.exp(-near * near - hours * hours / 14 - bands * bands / 2.5))
    return best


def line(*fields):
    text = "\t".join(str(f) for f in fields)
    return f"{text}\t{zlib.crc32(text.encode()):08x}\n"


class Radio:
    def __init__(self, state):
        self.reset(state)

    def reset(self, state):
        self.state = state
        self.claimed = state != "unclaimed"
        self.config = {"callsign": "", "grid": "", "power_dbm": 50,
                       "collect": state not in ("collecting_off", "unclaimed")}
        self.reports = 0 if state in ("no_reports", "unclaimed") else 18412
        self.started = time.time() - 90000

    def forecast_state(self):
        if self.state == "no_station" and self.config["grid"]:
            return "ready"
        return self.state if self.state in ("calculating", "no_station", "failed", "none") \
            else "ready"

    def forecast_id(self):  # another one after every change of the inputs
        return zlib.crc32(json.dumps([hour_now(), self.config, self.reports]).encode())

    def status(self):
        s, now = self.state, int(time.time())
        off, sunless = s == "disconnected", s == "solar_missing"
        ready = self.forecast_state() == "ready"
        call = self.config["callsign"] or ("" if s == "no_station" else "Q0AAA")
        problem = {"failed": "not enough memory " + EVIL, "markup": EVIL}.get(s, "")
        return {
            "agent": "AetherForecast", "version": "0.2.2", "uptime_s": 90000,
            "clock_synced": s != "clock",
            "callsign": EVIL if s == "markup" else call,
            "grid": self.config["grid"] or ("" if s == "no_station" else "JJ00aa"),
            "collect": self.config["collect"],
            "radio": {"connected": not off, "transmitting": False, "band": 0 if off else 20,
                      "mode": EVIL if s == "markup" else "" if off else "DIGU"},
            "feed": {"connected": not off and self.config["collect"], "since": now - 7200,
                     "reports": 212 if self.reports else 0,
                     "last_report": now - 260 if self.reports else 0},
            "history": {"reports": self.reports, "stations": 1263 if self.reports else 0,
                        "first_hour": hour_now() - 330 if self.reports else 0,
                        "last_hour": hour_now() if self.reports else 0, "saved": self.reports,
                        "damaged_lines": 3 if s == "save_failed" else 0,
                        "save_failed": s == "save_failed"},
            "solar": {"f107": None if sunless else 148, "ap": None if sunless else 7,
                      "k": None if sunless else 6.0 if s == "storm" else 2.33,
                      "fetched": 0 if sunless else now - 1800,
                      "problem": "services.swpc.noaa.gov did not answer" if sunless else problem},
            "forecast": {"state": self.forecast_state(), "issue_hour": hour_now() if ready else 0,
                         "id": self.forecast_id(), "seconds": 12.3, "receivers": 1100 if self.reports else 0,
                         "reports": self.reports if ready else 0, "stations": 1263 if self.reports and ready else 0,
                         "problem": problem, "weights": "" if s == "none" else "0123456789ab"},
            "load": {"rss_kb": 41000, "cpu_s": 73.5},
        }

    def activity(self, hours):
        rows = []
        if self.reports:
            for back in range(min(hours, 330)):
                hour = hour_now() - back
                day = hour // 24
                if day % 7 == 3 or not 11 <= hour % 24 <= 11 + (day * 5) % 11:
                    continue
                for band in (20, 15):
                    heard = 0 if hour % 5 == 0 else 3 + (hour * band) % 60
                    rows.append({"hour": hour, "band": band, "stations": heard,
                                 "transmitted": 12})  # minutes
        return {"hours": rows}


class Handler(BaseHTTPRequestHandler):
    radio = None
    page = Path(__file__).with_name("index.html")

    def log_message(self, *_):
        pass

    def reply(self, code, body, kind="application/json"):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Content-Security-Policy", POLICY)  # as agent.cpp sends it
        self.end_headers()
        self.wfile.write(data)

    def error(self, code, text):
        self.reply(code, {"error": text})

    def allowed(self):
        if self.radio.state != "unauthorized" and self.radio.claimed \
                and self.headers.get("Authorization") == f"Bearer {TOKEN}":
            return True
        self.error(401, "the admin token is missing or wrong")
        return False

    def number(self, query, name, low, high):
        try:
            value = float(query[name][0])
        except (KeyError, ValueError):
            return None
        return value if low <= value <= high else None

    def do_GET(self):
        url = urlsplit(self.path)
        query, radio = parse_qs(url.query), self.radio
        if url.path == "/":
            return self.reply(200, self.page.read_bytes(), "text/html; charset=utf-8")
        if url.path == "/mock":
            return self.reply(200, STATES)
        if url.path.startswith("/mock/"):
            state = url.path[6:]
            if state not in STATES:
                return self.error(404, "no such state")
            radio.reset(state)
            self.send_response(302)
            self.send_header("Location", "/")
            self.send_header("Content-Length", "0")
            return self.end_headers()
        if radio.state == "broken":
            return self.error(500, "made-up fault")
        if url.path == "/v1/status":
            return self.reply(200, radio.status())
        if url.path == "/v1/config":
            return self.reply(200, {"config": radio.config, "claimed": radio.claimed})
        if url.path == "/v1/activity":
            if not self.allowed():
                return None
            hours = self.number(query, "hours", 1, 672)
            return self.error(400, "hours is 1 to 672") if hours is None \
                else self.reply(200, radio.activity(int(hours)))
        if url.path == "/v1/history":
            return self.allowed() and self.reply(
                200, line("R", hour_now(), 20, "Q0AAA", "Q0BBB", "FT8", "0000000000000f",
                          -12, "PM95").encode(), "text/plain")
        if url.path in ("/v1/map", "/v1/place"):
            if radio.forecast_state() != "ready":
                return self.error(503, "the forecast is not ready")
            return self.map(query) if url.path == "/v1/map" else self.place(query)
        return self.error(404, "no such page")

    def map(self, query):
        band, hour = self.number(query, "band", 10, 80), self.number(query, "hour", 0, 1e9)
        now = hour_now()
        if band not in BANDS or hour is None or not now <= hour <= now + 24:
            return self.error(400, "no such band or hour")
        cells = [round(chance(87.5 - 5 * row, -178 + 4 * column, int(band), int(hour)))
                 for row in range(36) for column in range(90)]
        return self.reply(200, {"issue_hour": now, "hour": int(hour), "band": int(band),
                                "columns": 90, "rows": 36, "chance": cells})

    def place(self, query):
        lat, lon = self.number(query, "lat", -90, 90), self.number(query, "lon", -180, 180)
        if lat is None or lon is None:
            return self.error(400, "lat and lon are needed")
        now, away = hour_now(), km(STATION, (lat, lon))
        nearby = sum(km(s[:2], (lat, lon)) < 1500 for s in SPOTS) if self.radio.reports else 0
        table = None if away <= 500 else [
            [round(chance(lat, lon, band, now + h), 1) for h in range(1, 25)] for band in BANDS]
        return self.reply(200, {"issue_hour": now, "first_hour": now + 1, "lat": lat, "lon": lon,
                                "receivers": nearby * 7, "distance_km": round(away),
                                "bands": BANDS, "chance": table})

    def do_POST(self):
        radio, path = self.radio, urlsplit(self.path).path
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
        origin = self.headers.get("Origin")
        if origin and urlsplit(origin).netloc != self.headers.get("Host"):
            return self.error(403, "this request came from another site")
        kind = "text/plain" if path == "/v1/history" else "application/json"
        if (self.headers.get("Content-Type") or "").split(";")[0].strip() != kind:
            return self.error(415, f"Content-Type must be {kind}")
        if radio.state == "broken":
            return self.error(500, "made-up fault")
        if (radio.claimed or path != "/v1/config") and not self.allowed():
            return None
        if path == "/v1/config":
            try:
                new = json.loads(body)
                known = {"callsign": str, "grid": str, "power_dbm": int, "collect": bool}
                good = all(type(value) is known[key] for key, value in new.items())
                good = good and 0 <= new.get("power_dbm", 0) <= 60
            except (ValueError, KeyError, AttributeError):
                good = False
            if not good:
                return self.error(400, "a setting is wrong")
            radio.config.update(new)
            answer = {"config": radio.config}
            if not radio.claimed:
                radio.claimed = True
                answer["admin_token"] = TOKEN
            return self.reply(200, answer)
        if path == "/v1/history":
            lines = body.decode("utf-8", "replace").splitlines()
            good = sum(f"{zlib.crc32(t.encode()):08x}" == c
                       for t, _, c in (row.rpartition("\t") for row in lines))
            if not good:
                return self.error(400, "this is not a history file")
            radio.reports += good
            return self.reply(200, {"reports": radio.reports, "damaged_lines": len(lines) - good})
        if path == "/v1/history/delete":
            radio.reports = 0
            return self.reply(200, {"deleted": True})
        return self.error(404, "no such page")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--port", type=int, default=48998)
    parser.add_argument("--state", choices=STATES, default="ready")
    options = parser.parse_args()
    Handler.radio = Radio(options.state)
    server = ThreadingHTTPServer(("127.0.0.1", options.port), Handler)
    print(f"http://127.0.0.1:{server.server_port}/  state: {options.state}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass  # Ctrl-C is how it is stopped


if __name__ == "__main__":
    main()
