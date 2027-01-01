# Kalshi Event Risk Desk (C++ Backend)

A C++ backend for Kalshi market analytics: ingest market data, compute features, emit alerts, and serve an HTTP API for a trading desk UI or scripts.

## Project Summary
Kalshi Event Risk Desk is a production‑style market analytics backend with a sharp, desk‑grade UI. It ingests Kalshi markets, computes microstructure features, flags shocks, and serves a real‑time console for exploration and risk signals. The UI includes a market explorer, live refresh controls, an order‑book style view, an alert timeline, and a correlation heatmap. It’s built in C++ with a clean service architecture, SQLite persistence, and a lightweight HTTP server—fast, inspectable, and interview‑ready.

## Architecture
- `kalshi::KalshiClient`: REST client (public + optional signed requests)
- `analytics::FeatureEngine`: normalize markets into feature rows
- `analytics::AlertEngine`: detect jumps and liquidity stress
- `storage::SQLiteStore`: persistence for markets, features, alerts
- `server::HttpServer`: HTTP endpoints + static UI

## Build
Dependencies:
- CMake 3.20+
- C++17 compiler
- libcurl
- OpenSSL
- sqlite3

```bash
cmake -S . -B build
cmake --build build
```

Offline/system deps build (no FetchContent downloads):
```bash
cmake -S . -B build -DKALSHI_FETCH_DEPS=OFF -DKALSHI_PREFER_SYSTEM_DEPS=ON
cmake --build build
```

## Run
```bash
mkdir -p data                      # the default KALSHI_DB_PATH lives here
export KALSHI_ENV=prod             # public production market data, no keys needed
export KALSHI_DB_PATH=data/kalshi.db
export KALSHI_REFRESH_LEAGUES=nfl,nba
./build/kalshi_risk_desk
```

One-time refresh (no server; exits non-zero if the refresh fails):
```bash
KALSHI_REFRESH_LEAGUES=nfl ./build/kalshi_risk_desk --once
```

Optional auth (needed for private endpoints like portfolio):
```bash
export KALSHI_API_KEY=your_key
export KALSHI_PRIVATE_KEY=/path/to/private_key.pem
```

**API keys are only required for private endpoints (portfolio/trading).** Public market and event data works without keys on both demo and prod.

## Refreshing sports markets
`POST /markets/refresh` pulls markets from Kalshi, computes features and alerts, and stores them.

| Param | Default | Meaning |
|---|---|---|
| `league` | – | League alias(es), comma-separated or repeated: `league=nfl,nba` |
| `series_ticker` | – | Kalshi series ticker(s), comma-separated or repeated: `series_ticker=KXNHLGAME` |
| `status` | `open` | Kalshi market status: `unopened`, `open`, `paused`, `closed`, `settled`, or `all` for no filter |
| `limit` | `100` | Max markets **per series** (1–5000). With no league/series it is the total. |

- `league` and `series_ticker` can be combined; duplicates are dropped.
- Multivariate "combo" markets are always excluded (`mve_filter=exclude`). Without that, an unfiltered page on prod is almost entirely `KXMVECROSSCATEGORY-…` parlays.
- Each series is queried separately (Kalshi returns nothing for a comma-separated `series_ticker`) and followed through cursor pagination (pages of up to 1000) until `limit` or the last page.
- All pages are fetched before anything is stored, so a failed refresh leaves the database untouched.
- For league/series refreshes, event metadata (event title, sub-title, category) is looked up through `GET /events?series_ticker=…`. Unfiltered refreshes skip this, so those markets have no event title or category.

League aliases (`GET /leagues` returns this list):

| League | Series | Kalshi series title |
|---|---|---|
| `nfl` | `KXNFLGAME` | NFL Game |
| `nba` | `KXNBAGAME` | NBA Game |
| `ncaaf` | `KXNCAAFGAME` | College Football Game |
| `ncaaf_champ` | `KXNCAAF` | NCAAF Championship (CFP national title winner) |
| `ncaamb` | `KXNCAAMBGAME` | Men's College Basketball Game |
| `ncaawb` | `KXNCAAWBGAME` | Women's College Basketball Game |
| `nhl` | `KXNHLGAME` | NHL Game |
| `mlb` | `KXMLBGAME` | Professional Baseball Game (no open markets in the off-season) |
| `epl` | `KXEPLGAME` | English Premier League Game |

Examples:
```bash
curl -X POST 'http://localhost:8080/markets/refresh?league=nfl'
curl -X POST 'http://localhost:8080/markets/refresh?league=nba,nhl&limit=50'
curl -X POST 'http://localhost:8080/markets/refresh?series_ticker=KXNBASPREAD&status=open'
```

Success response:
```json
{
  "status": "ok",
  "limit": 100,
  "market_status": "open",
  "series": [{"series_ticker": "KXNFLGAME", "markets": 30}],
  "markets": 30,
  "alerts": 0,
  "warnings": []
}
```
`warnings` lists non-fatal problems, for example event metadata that could not be fetched. The markets are still stored in that case.

### Errors
Failures return a non-200 status and a JSON body with `"status": "error"` and an `error` message:
- `400`: invalid local input (bad `limit`, unknown `league`), or Kalshi rejected the forwarded parameters (for example `status=bogus`). In the second case `upstream_status` is `400`.
- `502`: any other upstream failure (network error, Kalshi 5xx or 404, rate limiting that persists after retries, unexpected response body). `upstream_status` holds Kalshi's HTTP status, or `0` when no response was received.

```json
{"status": "error", "error": "series KXNFLGAME: Kalshi HTTP 400: bad_request: invalid status filter", "upstream_status": 400}
```
Kalshi 429/502/503/504 responses are retried up to 3 times with backoff (0.5s, 1s, 2s) first.

## Units
Prices are in **cents (0–100)** everywhere: storage, the API and alert thresholds. Kalshi now quotes dollar strings (`yes_bid_dollars: "0.4200"`), which are converted so `$0.42 → 42.0`. This matches Kalshi's legacy integer-cent fields, which are still used as a fallback when the `*_dollars` fields are missing.

- `yes_bid`, `yes_ask`, `no_bid`, `no_ask`, `last_price`, and feature `mid`/`spread`: cents
- `prob`: `price / 100`, a 0–1 implied probability
- `volume`, `volume_24h`, `open_interest`: contracts (may be fractional; from Kalshi `*_fp` fields)
- `KALSHI_ALERT_JUMP=5.0` fires `price_jump` when the mid moves ≥ 5¢ between refreshes; `KALSHI_ALERT_SPREAD=10.0` fires `wide_spread` when ask − bid ≥ 10¢
- `updated_at` is when this server observed the snapshot (UTC)

## UI
The UI is served from `ui/` by the C++ server.

```bash
open http://localhost:8080
```

## API Endpoints
- `GET /health`
- `GET /leagues`: league aliases accepted by refresh
- `GET /markets?limit=200&search=...`: stored markets. `search` matches ticker, event/series ticker, category, market title, `yes_sub_title`, event title and event sub-title (case-insensitive substring).
- `GET /events?limit=200&search=...`: stored markets grouped by event, with the event `title`, `sub_title`, `series_ticker`, `category`, `market_count` and `total_volume`
- `POST /markets/refresh?league=nfl&series_ticker=...&status=open&limit=100`: see [Refreshing sports markets](#refreshing-sports-markets)
- `GET /alerts?limit=50`
- `GET /features/{TICKER}?limit=50`

`limit` on the GET endpoints must be an integer from 1 to 10000 (otherwise `400`).

Example `GET /markets` row:
```json
{
  "ticker": "KXNFLGAME-27JAN03DENNE-NE",
  "event_ticker": "KXNFLGAME-27JAN03DENNE",
  "series_ticker": "KXNFLGAME",
  "title": "New England wins",
  "yes_sub_title": "New England",
  "event_title": "Denver vs New England",
  "event_sub_title": "DEN vs NE (Jan 3)",
  "category": "Sports",
  "status": "active",
  "yes_bid": 42.0, "yes_ask": 43.0, "no_bid": 57.0, "no_ask": 58.0, "last_price": 43.0,
  "volume": 61571.92, "volume_24h": 17085.88, "open_interest": 58640.84,
  "updated_at": "2027-01-01T20:57:20Z"
}
```

## Configuration
Environment variables:
- `KALSHI_ENV` = `demo` or `prod`
- `KALSHI_BASE_URL` overrides default API root
- `KALSHI_API_KEY` for authenticated endpoints
- `KALSHI_PRIVATE_KEY` path to RSA private key PEM
- `KALSHI_DB_PATH` path to SQLite DB (its directory must exist)
- `KALSHI_PORT` HTTP server port
- `KALSHI_REFRESH_ON_START` true/false: run a refresh before serving
- `KALSHI_REFRESH_LEAGUES` league aliases for the startup / `--once` refresh, e.g. `nfl,nba`
- `KALSHI_REFRESH_SERIES` series tickers for the startup / `--once` refresh, e.g. `KXNHLGAME`
- `KALSHI_REFRESH_STATUS` market status for the startup / `--once` refresh (default `open`, `all` = no filter)
- `KALSHI_REFRESH_LIMIT` max markets per series for the startup / `--once` refresh (default 100, max 5000)
- `KALSHI_ALERT_JUMP` mid-price jump threshold in cents (default 5.0)
- `KALSHI_ALERT_SPREAD` bid/ask spread threshold in cents (default 10.0)

An invalid refresh configuration (unknown league, bad limit) makes the process exit with code 2. If the startup refresh fails at runtime, the error is logged and the server keeps serving stored data.

## Build Troubleshooting (macOS)
If CMake can’t find dependencies, install them locally:
```bash
brew install cmake curl openssl@3 sqlite3
brew install nlohmann-json spdlog cpp-httplib
```

If you want to avoid network fetches entirely:
```bash
cmake -S . -B build -DKALSHI_FETCH_DEPS=OFF -DKALSHI_PREFER_SYSTEM_DEPS=ON
```

## Build Troubleshooting (Linux)
Ubuntu/Debian:
```bash
sudo apt-get update
sudo apt-get install -y cmake g++ libcurl4-openssl-dev libssl-dev libsqlite3-dev \
  nlohmann-json3-dev libspdlog-dev
```

Fedora:
```bash
sudo dnf install -y cmake gcc-c++ libcurl-devel openssl-devel sqlite-devel \
  nlohmann-json-devel spdlog-devel
```

If cpp-httplib isn’t available via your package manager, enable FetchContent:
```bash
cmake -S . -B build -DKALSHI_FETCH_DEPS=ON
```

## Build Troubleshooting (Windows)
Recommended with vcpkg:
```powershell
vcpkg install curl openssl sqlite3 nlohmann-json spdlog cpp-httplib
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=C:/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build
```

## Notes on Auth
This project signs requests using RSA-PSS SHA256. The signature payload is constructed as:
`timestamp + method + path + body`.

If Kalshi updates its signing scheme, adjust `kalshi::KalshiClient::BuildAuthHeaders` accordingly.
