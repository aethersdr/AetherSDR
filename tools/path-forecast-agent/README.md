# AetherForecast

A container for FLEX-8000 radios that keeps a history of who heard
the operator's signal, forecasts who will hear it next, and shows both on a web
page. It is built like AetherWSPR (`tools/wspr-agent`): one static program in
an otherwise empty image, settings in the container's writable layer, LAN
callers only.

It only listens. On the radio's API it is a non-GUI client that subscribes to
status and asks for `info`. It makes no slice and no stream, and has no code
that can key the radio.

## Parts

| File | Does |
|---|---|
| `agent.cpp` | Settings, radio status, PSK Reporter live feed, web server |
| `history.{h,cpp}` | The saved history: merging, file, export and import |
| `forecast.{h,cpp}` | Runs the engine of `src/core/PathForecast*.cpp`, compiled unchanged against `qtlite/` |
| `solar.{h,cpp}`, `https.zig` | NOAA's solar values over HTTPS |
| `web/index.html` | The page, one file, built into the program |
| `embed.cpp` | Builds the page and the trained weights in |
| `build.py` | Builds and packages it with zig 0.17.0 |

## History file

`history.tsv` holds one record per line, tab separated, ending in the CRC-32 of
what comes before the last tab (8 hex digits). Rows only ever add minutes, so
the same row twice changes nothing and lines can be appended. Hours are whole
hours since the Unix epoch; bit n of `minutes` (hex) is minute n of the hour.

    R <hour> <band m> <own call> <far call> <mode> <minutes> <best SNR or -> <locator> <crc>
    C <hour> <kind> <band m> <own call> <mode> <minutes> <crc>

An empty mode is `-`. Kinds: 0 the live feed was connected, 1 the radio
transmitted (band 0: unknown), 2 the radio was being watched. Without 0 and 2, a
missing report or transmission has no meaning. The columns are those of the
tables in AetherSDR's `path-reports.db`, which has no kind 2. Kept 30 days, at
most 200,000 reports: above that the oldest 10,000 go. A full history takes about 300 MB of memory while a forecast is made. Damaged lines are skipped and counted.

## Web API: TCP 48998, LAN callers only

JSON. Times are Unix seconds, or hours since the epoch where named `hour`.
Every POST needs `Content-Type: application/json` and, once a token was issued,
`Authorization: Bearer <token>`. A POST whose `Origin` is another site is refused,
and so is any `/v1/` request to a public host name: use the radio's address, a
name without a dot, or one under `.local`, `.lan`, `.internal`, `.home.arpa` or `.ts.net`.

| Request | Answer |
|---|---|
| `GET /` | The page |
| `GET /v1/status` | See below |
| `GET /v1/config` | `{"config":{…},"claimed":bool}` |
| `POST /v1/config` | Any subset of the settings. The first one is open and returns `admin_token` |
| `GET /v1/activity?hours=N` (token) | `{"hours":[{"hour":H,"band":20,"stations":3,"transmitted":12}]}`, newest 28 days at most |
| `GET /v1/map?band=20&hour=H` | One band and hour of the forecast |
| `GET /v1/place?lat=..&lon=..` | Every band, 24 hours, for one place |
| `GET /v1/history` (token) | The history file |
| `POST /v1/history` (token) | Merges a history file (`Content-Type: text/plain`): `{"reports":N,"damaged_lines":N}` |
| `POST /v1/history/delete` (token) | Deletes the history: `{"deleted":true}` |

Settings: `callsign` and `grid` (empty: the radio's own), `power_dbm` (0-60),
`collect` (bool, off until turned on).

`/v1/status`:

    {"agent":"AetherForecast","version":"0.2.2","uptime_s":1,"clock_synced":true,
     "callsign":"Q0AAA","grid":"AA00aa","collect":true,
     "radio":{"connected":true,"transmitting":false,"band":20,"mode":"DIGU"},
     "feed":{"connected":true,"since":1,"reports":10,"last_report":1},
     "history":{"reports":10,"stations":5,"first_hour":1,"last_hour":2,"saved":10,
                "damaged_lines":0,"save_failed":false},
     "solar":{"f107":148,"ap":7,"k":2.33,"fetched":1,"problem":""},
     "forecast":{"state":"ready","id":1,"issue_hour":1,"seconds":12.3,"receivers":40,
                 "reports":9,"stations":5,
                 "problem":"","weights":"<first 12 of the sha256>"},
     "load":{"rss_kb":1,"cpu_s":1.0,"radio_busy_pct":9,"radio_available_kb":1650000}}

`load.radio_*` is the whole radio, the rest is this program. `history` counts the
reports of the present callsign, and `saved` those of every callsign. `forecast.reports`
and `.stations` are what the forecast was made from: complete hours and its own bands.

`forecast.id` changes with every new forecast, also within an hour.
`forecast.state`: `none` (no weights in this build), `no_station`, `calculating`,
`ready`, `failed`. A solar value that is not known is `null`, and the forecast
then uses quiet ones; `problem` says so.

`/v1/map`: `{"issue_hour":H,"hour":H,"band":20,"columns":90,"rows":36,
"chance":[…]}`: 0-100, whole percent, north to south, west to east from 180 W.

`/v1/place`: `{"issue_hour":H,"first_hour":H,"lat":..,"lon":..,"receivers":3,
"distance_km":8000,"bands":[80,…,10],"chance":[[24 percents] per band]}`, one
decimal. `receivers` is 0 when nobody known is within 500 km. `distance_km` of
500 or less is outside what the forecast knows, and `chance` is then `null`.
A forecast that is not ready answers 503.

Errors are `{"error":"…"}`: 400 for a wrong value, 401 without the token, 403 for
another site or a public host name, or for a first save by host name instead of IP address, 413 and 415.
`first_hour` is `issue_hour` + 1, and a map can be asked for `issue_hour` to
`issue_hour` + 48. `transmitted` is in minutes. A lost token cannot be recovered:
remove the container and install it again, which also deletes the history.

## Install and first save

No release has a package yet. Build one, install the `.tar.gz` on the radio as a
container (in AetherSDR: **Waveforms > Install**), and open `http://<radio>:48998`.

**The first save sets the owner.** Until then anyone on the network can save the
settings and gets the admin token, so open the page and save once right after
installing. The token is shown only then: keep it. If it is lost, or someone else
was first, remove the container and install it again. Do not forward the port to
the internet: callers could then look like callers on the network.

A new version replaces the container, with its history and token. Download the
history first, and restore it afterward.

## Build and test

    python3 -I build.py --output OUT --host [--weights FILE]
    python3 -I test_agent.py OUT/aether-forecast-host

Without `--weights` the program collects reports and has no forecast. The
weights are not in the repository. `engine_test.cpp` and `solar_test.cpp` say
how to build and run them.
