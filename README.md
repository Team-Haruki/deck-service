# Deck Service

A high-performance HTTP service for **Project Sekai** deck recommendation, powered by a C++ computation engine with a Rust/Axum HTTP layer.

## Architecture

```
HTTP Request → Axum (Rust) → JSON FFI Bridge → C++ Engine → JSON Response
```

- **Rust + Axum** — async HTTP server with JSON request/response handling
- **C FFI Bridge** (`cpp_bridge/`) — translates between Rust and the C++ engine via JSON strings
- **C++ Engine** (`_cpp_src/`) — Team Haruki's maintained [sekai-deck-recommend-cpp](https://github.com/Team-Haruki/sekai-deck-recommend-cpp) fork, consumed here as core C++ sources through a C/Rust FFI bridge
- **Zig** — builds the C++ bridge/engine archive for static/cross targets (through `build.zig`, or `zig c++` directly on macOS hosts)

The `cargo zigbuild` musl build (and the Docker image) is **fully statically linked** with no runtime dependencies, ideal for minimal container images. A native `cargo build` links the platform C++ runtime (libstdc++ on Linux GNU, libc++ on macOS); the `deck-service-linux-x64` release asset is such a glibc build.

## Prerequisites

For deck-service itself:

- [Rust](https://rustup.rs/) ≥ 1.85 (edition 2024)
- [Zig](https://ziglang.org/download/) 0.15.x (the Dockerfile pins 0.15.2) — for cross-compilation
- [cargo-zigbuild](https://github.com/rust-cross/cargo-zigbuild) — for cross-compilation
- `g++` / libstdc++ headers — for Linux GNU host builds (`cargo build`)

```bash
cargo install cargo-zigbuild
rustup target add x86_64-unknown-linux-musl
```

The upstream C++ repository also publishes Python and WebAssembly packages. Its
own packaging workflows use CMake, Python 3.10+, `uv`, and `emsdk`, but those are
not required for building this HTTP service unless you are working directly on
the upstream package targets.

## Building

### Clone C++ source

The C++ source is gitignored. Builds are pinned to the upstream commit in
`cpp-engine.ref` (on Team Haruki's `master` branch); CI, release builds and the
Dockerfile all use that pin. Clone it into `_cpp_src/` with submodules:

```bash
./scripts/prepare-cpp-engine.sh
```

The script does nothing when `_cpp_src/` is already at the pinned commit;
otherwise it deletes `_cpp_src/` and clones it again, so keep local engine edits
in a separate checkout.

You can also keep the C++ repository elsewhere and point builds at it:

```bash
export DECK_CPP_SRC=/path/to/sekai-deck-recommend-cpp
```

### Native build (macOS / Linux)

```bash
cargo build --release
```

### Cross-compile to Linux x86_64 (static musl)

```bash
cargo zigbuild --release --target x86_64-unknown-linux-musl
```

Output: `target/x86_64-unknown-linux-musl/release/deck-service` (~4 MB, statically linked ELF)

## Running

```bash
# Path to the C++ engine's static data directory (default: ../../_cpp_src/data
# relative to the binary's directory, i.e. this repo's _cpp_src/data for
# target/release/deck-service).
# This is the upstream static data/, not runtime masterdata/music metas.
# Treated as read-only static data; the RL seed cache goes to DECK_RL_SEED_CACHE_FILE.
export DECK_DATA_DIR=/path/to/_cpp_src/data

# Optional: writable RL seed cache file (unset -> $DECK_DATA_DIR/rl_seed_cache.tsv;
# DECK_RL_SEED_CACHE_DISABLE=1 turns persistence off)
export DECK_RL_SEED_CACHE_FILE=/path/to/cache/rl_seed_cache.tsv

# Preferred: pull master data (and music metas) from the Haruki master registry.
# Plain http only (no TLS backend); replaces the mounted masterdata volume.
export DECK_REGISTRY_URL=http://registry.example:9998

# Legacy/deprecated: preload region masterdata from a mounted directory at startup
export DECK_MASTERDATA_BASE_DIR=/path/to/masterdata-root

# Optional (legacy directory path): poll mounted masterdata for changes (ms, default: 300000; 0 disables)
export DECK_MASTERDATA_REFRESH_MS=300000

# Optional: preload music metas at startup
export DECK_MUSICMETAS_BASE_DIR=/path/to/music-metas-root

# Optional: listen address (default: 0.0.0.0:3000)
export BIND_ADDR=0.0.0.0:3000

# Optional: log level control
export RUST_LOG=deck_service=info

# Optional: warn when waiting for an engine slot too long (ms)
export DECK_LOCK_WARN_MS=1000

# Optional: fail fast if an engine slot cannot be acquired in time (ms)
export DECK_LOCK_TIMEOUT_MS=30000

# Optional: warn when a single engine call runs too long (ms)
export DECK_ENGINE_WARN_MS=10000

# Optional: number of C++ engine instances kept in the pool (default: min(cpu_count, 4))
export DECK_ENGINE_POOL_SIZE=4

# Optional: inject a default recommend timeout_ms when the request does not provide one
export DECK_RECOMMEND_TIMEOUT_MS=15000

./deck-service
```

Masterdata, music metas, and userdata are application/runtime inputs. They are
not bundled by the upstream WebAssembly npm package, and deck-service follows
the same model: static engine data comes from `_cpp_src/data`, while region data
is loaded by startup env vars or update endpoints. Prefer `DECK_REGISTRY_URL`;
the masterdata directory path (`DECK_MASTERDATA_BASE_DIR` and
`POST /update/masterdata`) is legacy and deprecated.

## Upstream Packages

The upstream README documents these package targets:

- Python package: `haruki-sekai-deck-recommend-cpp`, installable with `uv add`, `uv pip install`, or `pip install`.
- Source install: `git clone --recursive`, then `uv pip install -e . -v` or `pip install -e . -v`.
- WebAssembly npm package: `npm/haruki-sekai-deck-recommend-cpp`, built with activated `emsdk` using `emcmake cmake -S . -B build_wasm -G Ninja -DCMAKE_BUILD_TYPE=Release`, `cmake --build build_wasm -j`, then `npm pack`.

deck-service does not import the Python or npm packages; it links the same C++
engine sources directly through `cpp_bridge/`.

## Docker

```bash
docker build -t deck-service .
docker run -p 3000:3000 -v deck-rl-cache:/cache deck-service
```

The container has three different mounts, each with its own role:

- `/data` is the engine's static data, baked into the image and read-only
  (`DECK_DATA_DIR=/data`).
- `/cache` holds the RL seed cache (`DECK_RL_SEED_CACHE_FILE=/cache/rl_seed_cache.tsv`)
  and must be writable by uid 65532: use a named volume (seeded with the right
  ownership from the image) or a host directory after `chown 65532:65532`. With a
  read-only root filesystem, mount a named volume or tmpfs there. At startup the
  service logs `RL seed cache enabled`, a not-writable warning, or `disabled`.
- Master data comes from `DECK_REGISTRY_URL`, or from a legacy masterdata
  directory mounted wherever `DECK_MASTERDATA_BASE_DIR` points.

The Docker image uses `scratch` as the base (only the static binary), resulting in a ~4 MB image.
By default it builds against `Team-Haruki/sekai-deck-recommend-cpp` branch
`master` at the commit in `cpp-engine.ref` (the single engine pin shared by the
Dockerfile, CI and release builds; `scripts/prepare-cpp-engine.sh` clones it into
`_cpp_src/` for local builds). Override `DECK_CPP_REPO`, `DECK_CPP_BRANCH`, or
`DECK_CPP_REF` as build args if you intentionally need a different engine checkout.

## API Reference

Most endpoints accept and return JSON. `/cache_userdata` and batch `/recommend`
use the binary protocol described below. Request bodies are limited to
128 MiB, except `POST /update/masterdata/json` (1000 MiB), which carries whole
master data snapshots; past the limit the response is 413.

Request input is validated before it reaches the engine: a scalar field of the
wrong JSON type (for example `"limit": "10"` or `"filter_other_unit": 1`) or an
integer outside the 32-bit range is rejected with an error rather than being
read as `0`/`false`, and no option can name a file on the server. Container
options of the wrong type (a non-object `ga_options` or `sa_options`, a
non-array `single_card_configs`) are ignored and the defaults apply, as before.

### Health Check

```
GET /health
→ "ok"
```

### Recommend Deck

```
POST /recommend
Content-Type: application/json
```

**Required fields:**

| Field | Type | Description |
| --- | --- | --- |
| `region` | `string` | Game region (e.g. `"jp"`, `"tw"`, `"en"`) |
| `live_type` | `string` | Live type (`"multi"`, `"solo"`, `"cheerful"`, `"challenge"`) |
| `music_id` | `int` | Music ID |
| `music_diff` | `string` | Difficulty (`"easy"`, `"normal"`, `"hard"`, `"expert"`, `"master"`, `"append"`) |

**Optional fields:**

| Field | Type | Description |
| --- | --- | --- |
| `target` | `string` | Optimization target (`"score"`, `"skill"`, `"power"`, `"bonus"`) |
| `algorithm` | `string` | Search algorithm (`"dfs"`, `"ga"`, `"dfs_ga"`, `"rl"`, `"xbb"`; `"xbb"` is a branch-and-bound search that returns the exact top decks when it completes, usually within a few milliseconds; if `timeout_ms` expires first it returns the best decks found so far. Not available for `target_bonus_list`) |
| `userdata_hash` | `string` | Hash returned by `/cache_userdata` for server-side cached userdata |
| `user_data_str` | `string` | User data as inline JSON string |
| `event_id` | `int` | Event ID |
| `event_me_unit` | `string` | Memory-event simulation: `light_sound`, `idol`, `street`, `theme_park`, `school_refusal`, or `piapro`. All attributes +25%; native unit characters +75% total, plus mastery. Human units exclude virtual singers. Marathon only; cannot combine with other event/custom bonus selectors. |
| `event_attr` | `string` | Event attribute |
| `event_unit` | `string` | Event unit |
| `event_type` | `string` | Event type |
| `world_bloom_event_turn` | `int` | World bloom event turn |
| `world_bloom_finale_turn` | `int` | Simulated World Bloom finale turn (`2` or `3`) |
| `world_bloom_character_id` | `int` | World bloom character ID |
| `challenge_live_character_id` | `int` | Challenge live character ID |
| `limit` | `int` | Max number of result decks (1–1000, default 10) |
| `member` | `int` | Deck member count (2–5, default 5) |
| `timeout_ms` | `int` | Timeout in milliseconds |
| `rarity_*_config` | `object` | Card config per rarity (`1`, `2`, `3`, `birthday`, `4`) |
| `single_card_configs` | `array` | Per-card overrides |
| `support_master_max` | `bool` | Treat support cards as max master rank |
| `support_skill_max` | `bool` | Treat support cards as max skill level |
| `filter_other_unit` | `bool` | Filter cards from other units |
| `fixed_cards` | `int[]` | Cards that must be in the deck |
| `fixed_characters` | `int[]` | Characters that must be in the deck; the first one leads it, unless `forced_leader_character_id` names the leader of a World Link finale |
| `forced_leader_character_id` | `int` | Force the leader card's character ID |
| `target_bonus_list` | `int[]` | Optional exact bonus targets for `target: "bonus"` (at most 1000 entries, each 0–100000) |
| `custom_bonus_character_ids` | `int[]` | Optional custom mixed-event bonus character IDs |
| `custom_bonus_attr` | `string` | Optional custom mixed-event bonus attribute |
| `custom_bonus_character_support_units` | `object` | Optional virtual singer support-unit constraints keyed by character ID |
| `skill_reference_choose_strategy` | `string` | Skill reference strategy passed through to the engine |
| `keep_after_training_state` | `bool` | Keep cards' existing after-training state |
| `multi_unit_bonus_evaluation` | `string` | How area item `multi_unit` effects (JP 7.0.0+) apply: `"by_deck"` (default, the client's rule), `"force_on"`, `"force_off"`; also accepted by `/calculate` |
| `multi_live_teammate_score_up` | `int` | Multi-live teammate score-up value (0–1000) |
| `multi_live_teammate_power` | `int` | Multi-live teammate power value (0–10000000) |
| `best_skill_as_leader` | `bool` | Prefer best skill as leader |
| `multi_live_score_up_lower_bound` | `float` | Lower bound for multi-live score-up |
| `skill_order_choose_strategy` | `string` | Skill order strategy passed through to the engine |
| `specific_skill_order` | `int[]` | Explicit skill order; required with, and only valid for, `skill_order_choose_strategy: "specific"`; exactly `member` indices in `0..member-1` |
| `music_chart` | `string` | Content of the official SUS chart of `music_id` and `music_diff`. Scores are computed from it instead of the music metas; solo and challenge live scores are replayed note by note for every skill order and the decks are sorted again. If it cannot be used, the music metas are used and `chart_error` says why |
| `micro_options` | `object` | Micro-timing, only used with `music_chart` and not for auto live: `enabled` (default `false`), `fps` (20–1000, default 120), `hit_sigma_ms` (0–1000, default 13), `hit_bias_ms` (-1000–1000, default 0), `success_rate` (0–1, one rate for every micro point, overrides the other three). The expected gain is added to `score` and `live_score`. Multi live is calculated for the room owner; the skill windows of the other players open later |
| `sa_options` | `object` | Simulated annealing parameters, applied only with `algorithm: "sa"` (`run_num`, `max_iter`, `max_no_improve_iter` ≥ 1, `time_limit_ms` ≥ 0, `start_temprature` ≥ 0, `cooling_rate` in [0, 1]) |
| `ga_options` | `object` | Genetic algorithm parameters for `ga`, `dfs_ga`, and `rl` (`pop_size` 1–100000, `parent_size` 1–`pop_size`, `elite_size` 0–`pop_size`, `max_iter` and `max_no_improve_iter` ≥ 1, `crossover_rate` and `base_mutation_rate` in [0, 1]) |

`user_data_file_path` is not accepted: a request carrying it (even `null`) is
rejected with 400. Upload user data with `/cache_userdata` and pass
`userdata_hash`, or send it inline as `user_data_str` (at most 64 MiB; inline
user data is used for that call only and is not cached).

**Response:**

```json
{
  "decks": [
    {
      "score": 1234567,
      "live_score": 1200000,
      "mysekai_event_point": 0,
      "total_power": 280000,
      "base_power": 250000,
      "area_item_bonus_power": 15000,
      "character_bonus_power": 10000,
      "honor_bonus_power": 3000,
      "fixture_bonus_power": 1000,
      "gate_bonus_power": 1000,
      "event_bonus_rate": 250.0,
      "support_deck_bonus_rate": 10.0,
      "multi_live_score_up": 1.0,
      "cards": [
        {
          "card_id": 123,
          "total_power": 56000,
          "base_power": 50000,
          "event_bonus_rate": 50.0,
          "master_rank": 5,
          "level": 60,
          "skill_level": 4,
          "skill_score_up": 120.0,
          "skill_life_recovery": 0.0,
          "episode1_read": true,
          "episode2_read": true,
          "after_training": true,
          "default_image": "special_training",
          "has_canvas_bonus": false
        }
      ]
    }
  ]
}
```

With a `music_chart` in the request the result also has:

- per deck, `chart_score`: `score` (every note Perfect, for the requested skill order
  strategy), `score_min` / `score_max` (worst and best skill order), and with micro-timing
  `micro_score` (including the expected gain) and `micro_score_max` (every attempt
  succeeds), otherwise `null`
- `score_source`: `"chart"`, or `"music_metas"` with the reason in `chart_error` and
  `chart_error_code`: `parse_failed`, `music_not_found` (the master data does not have this
  music difficulty) or `note_count_mismatch`; both are `null` otherwise
- `micro_points`: the notes that can be moved into a skill window (`time`, `note_type`,
  `critical`, `skill_index`, `aim_ms`, `earliest_ms`, `latest_ms`, `success_rate`,
  `skill_score`)

### Cache Userdata

```
POST /cache_userdata
Content-Type: application/octet-stream
```

Request body: zstd-compressed binary protocol with exactly one userdata JSON
segment.

Response:

```json
{ "userdata_hash": "..." }
```

Use the returned `userdata_hash` in later `/recommend` requests to avoid
resending large userdata payloads.

The server bounds cached payloads by count, bytes and idle time (see
[User data cache limits](#user-data-cache-limits)). A hash is tagged with a region the first time a request uses
it; a master data or music metas update for one region drops the hashes tagged
with that region and the hashes no request has used yet. Hashes used only with
other regions stay cached. A dropped hash makes the next request fail with
`400 User data not found for userdata_hash`; call `/cache_userdata` again.

### Batch Recommend

```
POST /recommend
Content-Type: application/octet-stream
```

Request body: zstd-compressed binary protocol with exactly one JSON segment:

```json
{
  "region": "jp",
  "userdata_hash": "...",
  "batch_options": [
    {
      "live_type": "multi",
      "music_id": 74,
      "music_diff": "expert",
      "algorithm": "ga",
      "timeout_ms": 15000
    }
  ]
}
```

`batch_options` holds at most 256 items; items may not carry
`user_data_file_path` (400).

Items of the same song can share one copy of its chart: put it in the optional top-level
`music_charts` object and refer to it with `music_chart_ref` instead of `music_chart`.

```json
{
  "region": "jp",
  "userdata_hash": "...",
  "music_charts": { "74-expert": "#TITLE ..." },
  "batch_options": [
    {
      "live_type": "challenge",
      "challenge_live_character_id": 21,
      "music_id": 74,
      "music_diff": "expert",
      "music_chart_ref": "74-expert"
    }
  ]
}
```

The keys are chosen by the caller and only valid within the request. An unknown key, or an
item with both `music_chart` and `music_chart_ref`, rejects the whole request (400), and so
does `music_chart_ref` outside a batch. The decompressed request may not exceed 64 MiB.

Response: JSON array of per-item results with `alg`, `cost_time`, `wait_time`,
and either `result` or `error`.

Successful `result` objects include `cost_ms`, the C++ search-algorithm wall
time in milliseconds. It excludes option/userdata parsing and result
conversion. The outer `cost_time` remains the complete per-item engine-call
time in seconds for backward compatibility.

Batch execution adapts to the configured concurrency model. With the default
`DECK_ENGINE_THREADS=1`, items use separate instances from the Rust engine
pool. When `DECK_ENGINE_THREADS` is greater than 1, the batch uses one engine
checkout and the C++ engine's persistent worker pool, which prevents nested
parallel regions from oversubscribing the CPU. Batches that use
`music_chart_ref` always use the engine pool.

### Binary Protocol

For `application/octet-stream` endpoints, concatenate one or more segments as
`4-byte big-endian length + payload`, then zstd-compress the whole framed byte
stream. `/cache_userdata` and batch `/recommend` currently expect exactly one
segment.

### HTTP Content Coding

Every response carries `Accept-Encoding: zstd`: any endpoint accepts a
`Content-Encoding: zstd` request body (for example the JSON of
`/update/musicmetas/string`). The decoded body is held to the same limit as an
identity body for that route (128 MiB, or 1000 MiB for `/update/masterdata/json`) (413 past it, 400 for an invalid frame); any other
non-identity coding gets 415. JSON and text responses of 1 KiB or more are
zstd-encoded when the request's `Accept-Encoding` allows `zstd`. Clients send
zstd bodies only after seeing the advertisement, so old and new versions mix
safely. The octet-stream endpoints above are already zstd and are not encoded
twice.

### World Bloom Support Cards

```
POST /world_bloom/support_cards
{
  "region": "jp",
  "userdata_hash": "...",
  "world_bloom_finale_turn": 3,
  "forced_leader_character_id": 1,
  "support_master_max": true,
  "support_skill_max": true
}
```

Response: JSON array of support cards sorted by support bonus descending:

```json
[
  { "card_id": 123, "bonus": 12.5 }
]
```

### Calculate Fixed Deck

```
POST /calculate
Content-Type: application/json
```

Scores a deck the user already has instead of searching for one.

| Field | Type | Description |
| --- | --- | --- |
| `mode` | `string` | `"deck"` (user deck `deck_id`), `"challenge"` (challenge live solo deck of `character_id`) or `"live_full"` (either one, plus a solo live score) |
| `region` | `string` | Game region |
| `user_data_str` | `string` | User data as inline JSON string (required) |
| `deck_id` | `int` | User deck ID (`deck`, or `live_full`) |
| `character_id` | `int` | Challenge live character ID (`challenge`, or `live_full`) |
| `music_id` | `int` | Music ID (`live_full` only, required there) |
| `difficulty` | `string` | Music difficulty (`live_full` only, required there) |
| `skills` | `object[]` | Optional explicit skill order for `live_full`: entries with `cardId` (or `card_id`) and optional `seq` |
| `multi_unit_bonus_evaluation` | `string` | Same as for `/recommend` |

Response: `deck` and `challenge` return `{ "totalPower", "detail" }`;
`live_full` returns `{ "totalPower", "liveScore", "deckDetail", "liveDetail" }`.
`live_full` needs the region's music metas.

### User Data Cache Stats

```
GET /cache/stats
→ { "entries", "bytes", "max_bytes", "max_entries", "ttl_seconds", "evictions" }
```

See [User data cache limits](#user-data-cache-limits).

### Admin authentication

Every `/update/*` route is an admin route. When `DECK_ADMIN_TOKEN` is set, these
routes require `Authorization: Bearer <token>` and answer `401` (with
`WWW-Authenticate: Bearer`) otherwise; the check runs before the body is read or
decompressed. `DECK_ADMIN_TOKEN` takes one or more comma-separated tokens of at
least 16 characters, so a new token can be added before the old one is removed.
When it is unset the admin routes stay open, as in earlier versions, and startup
logs a warning. All other routes, including `GET /state/masterdata` and
`GET /cache/stats`, never need the token.

Rollout: deploy this version, make every caller (Haruki Cloud) send the header,
then set `DECK_ADMIN_TOKEN` on each node.

### Update Masterdata (registry / legacy directory)

```
POST /update/masterdata/registry
{ "region": "jp", "content_hash": "<optional: the registry contentHash the caller already knows>" }
→ { "status": "ok", "region": "jp", "contentHash": "…", "gitCommit": "…", "dataVersion": "…", "reloaded": true|false }
Pulls the region's current manifest from `DECK_REGISTRY_URL`; a matching
`content_hash` short-circuits without a round trip, an unchanged manifest only
re-checks music metas (conditional GET), a changed `contentHash` reloads.
502 when the registry cannot be reached, 503 when `DECK_REGISTRY_URL` is unset.
502 `registry master data has empty key tables: <names>` when any key table
(`areaItemLevels`, `areaItems`, `areas`, `cardEpisodes`, `cards`, `cardRarities`,
`characterRanks`, `gameCharacters`, `gameCharacterUnits`, `honors`,
`masterLessons`, `musicDifficulties`, `musics`, `musicVocals`, `skills`) is not
a non-empty JSON array; the region keeps its previously loaded data.

GET /state/masterdata
→ { "registryUrl": "http://…" | null, "regions": { "jp": { "contentHash", "gitCommit", "dataVersion", "loadedAt", "source": "registry", "musicMetasDigest", "missingOptionalKeys": ["ingameNotes", …] } }, "musicMetas": { "jp": "<sha256 hex>" } }
`musicMetas` is the sha256 of the music metas each region holds, whether the
registry or `/update/musicmetas/string` loaded them (a push also updates that
region's `musicMetasDigest`); a file-path push removes the entry. Clients
compare it with their own metas and skip an identical push.
Only registry-loaded regions are listed; directory-loaded regions have no
version identity and are omitted. `missingOptionalKeys` (sorted) is present
only when the loaded manifest lacked optional engine keys; the load still
succeeds, the engine treats those tables as empty, and a warn log
(`missing_optional_count`, `missing_optional`) is emitted. The engine's own
stderr line `master data key not found: <key>` keeps printing; the Rust warn is
the structured one. Missing World Link finale tables
(`worldBloomSupportDeckUnitEventLimitedBonuses` and friends) make finale
requests fail per request rather than compute a zero bonus.

POST /update/masterdata   (Deprecated: legacy directory path)
{ "base_dir": "/path/to/masterdata", "region": "jp" }
→ { "status": "ok", "deprecated": true, "replacement": "/update/masterdata/registry" }
Deprecated; use `POST /update/masterdata/registry`. Still served for existing
callers and slated for removal; no removal release is set. Status codes and error bodies are
unchanged; a successful response carries `Deprecation: true` and
`Link: </update/masterdata/registry>; rel="successor-version"`, and each call
logs a warning.
```

### Update Masterdata (from JSON)

```
POST /update/masterdata/json
{ "data": { "cards.json": "...", "skills.json": "..." }, "region": "jp" }
→ { "status": "ok" }
400 `masterdata lacks required keys: <names>` when a required key is absent.
400 `masterdata key tables are empty: <names>` when a key table (same list as
the registry path) is not a non-empty JSON array. Keys are normalised like the
engine does (`master/cards.json` → `cards`) before the check; the engine is
not touched on either 400. Missing optional keys never fail the push; they are
logged as a warning (`missing_optional_count`, `missing_optional`).
```

The directory path (`POST /update/masterdata`) is not audited: its files are
read inside the engine.

The `file_path` of `POST /update/musicmetas` and the directory that
`POST /update/masterdata` finally loads must lie inside a data location this
process is configured to read: `DECK_MASTERDATA_DIR`, `DECK_MASTERDATA_BASE_DIR`,
`DECK_MUSICMETAS_DIR`, `DECK_MUSICMETAS_BASE_DIR`, the files named by
`DECK_MUSICMETAS_FILE_<REGION>`, or the built-in `/data`, `/masterdata` and
`/app/data`. Paths are resolved (symlinks, `..`) first; anything else gets 400
`path is not inside a data directory configured for this service`. A music
metas file must be a regular file of at most 64 MiB. A `base_dir` outside these
locations is not refused: it is ignored and the directory is resolved from this
node's own locations (`/data/<region>`, `/masterdata/<region>`, ...), which is
what already happened when a caller's path did not exist on the node; the update
proceeds if that resolves to valid master data and returns 400 otherwise.

### Update Music Metas (from file)

```
POST /update/musicmetas
{ "file_path": "/path/to/music_metas.json", "region": "jp" }
→ { "status": "ok" }
```

### Update Music Metas (from string)

```
POST /update/musicmetas/string
{ "data": "{...json content...}", "region": "jp" }
→ { "status": "ok" }
```

## Environment Variables

| Variable | Default | Description |
| --- | --- | --- |
| `DECK_DATA_DIR` | (relative to binary) | Path to the C++ engine's static data directory |
| `DECK_ADMIN_TOKEN` | unset | Comma-separated bearer tokens (each at least 16 characters) required by the admin routes (`/update/*`); unset keeps them open and logs a warning. See [Admin authentication](#admin-authentication) |
| `DECK_RL_SEED_CACHE_FILE` | image: `/cache/rl_seed_cache.tsv`; binary: unset (→ `$DECK_DATA_DIR/rl_seed_cache.tsv`) | RL seed cache file read by the engine; its directory must be writable. Checked and logged at startup |
| `DECK_RL_SEED_CACHE_DISABLE` | unset | Set to the literal `1` to disable RL seed cache persistence |
| `DECK_REGISTRY_URL` | unset | Master registry base URL (plain http). When set, the regions in `DECK_REGISTRY_REGIONS` are loaded from `GET /v1/master/{region}/current` + `blob/{sha256}` and `GET /v1/metas/{region}/music_metas.json` instead of the directory variables below, which then only apply to regions not listed there |
| `DECK_REGISTRY_REGIONS` | `jp,en,cn,tw,kr` | CSV of regions served by the registry |
| `DECK_REGISTRY_REFRESH_MS` | `300000` | Poll interval for the registry manifest (`0` disables; a reload happens only when `contentHash` changes, music metas use `If-None-Match`) |
| `DECK_REGISTRY_FETCH_CONCURRENCY` | `8` | Parallel blob downloads per region load |
| `DECK_REGISTRY_TIMEOUT_MS` | `30000` | Per-request timeout against the registry |
| `DECK_MASTERDATA_DIR` / `DECK_MASTERDATA_BASE_DIR` | unset | Legacy (deprecated directory path): base directory used to preload region masterdata on startup |
| `DECK_MASTERDATA_REGIONS` | `jp,en,cn,tw,kr` | Legacy (deprecated directory path): CSV list of regions to preload masterdata for |
| `DECK_MASTERDATA_REFRESH_MS` | `300000` | Legacy (deprecated directory path): poll interval for mounted masterdata changes (`0` disables) |
| `DECK_MUSICMETAS_DIR` / `DECK_MUSICMETAS_BASE_DIR` | masterdata base, then `/app/data` | Base directory used to preload region music metas on startup |
| `DECK_MUSICMETAS_REGIONS` | `jp,en,cn,tw,kr` | CSV list of regions to preload music metas for |
| `DECK_MUSICMETAS_FILE_<REGION>` | unset | Explicit music metas file path for one region, e.g. `DECK_MUSICMETAS_FILE_JP` |
| `BIND_ADDR` | `0.0.0.0:3000` | HTTP server listen address |
| `RUST_LOG` | `deck_service=info` | Tracing log filter |
| `DECK_LOCK_WARN_MS` | `1000` | Warn threshold for waiting on an engine pool slot |
| `DECK_LOCK_TIMEOUT_MS` | `30000` | Fail-fast timeout for acquiring an engine pool slot |
| `DECK_ENGINE_WARN_MS` | `10000` | Warn threshold for a single FFI/engine operation |
| `DECK_ENGINE_POOL_SIZE` | `min(cpu_count, 4)` | Number of engine instances used for concurrent recommends |
| `DECK_USERDATA_CACHE_MAX_BYTES` | `268435456` | Userdata cache byte budget, including estimated entry metadata |
| `DECK_USERDATA_CACHE_MAX_ENTRIES` | `128` | Maximum cached userdata payloads (LRU) |
| `DECK_USERDATA_CACHE_TTL_SECONDS` | `1800` | Idle time after which a cached payload is dropped |
| `DECK_ENGINE_THREADS` | `1` | C++ engine-internal parallelism; keep `pool size × engine threads` within the available CPU count |
| `DECK_RECOMMEND_TIMEOUT_MS` | unset | Default `timeout_ms` injected into recommend requests when missing |

## Debugging Hung Requests

When investigating a suspected deadlock or long stall, start the service with:

```bash
export RUST_LOG=deck_service=debug
export DECK_LOCK_WARN_MS=500
export DECK_LOCK_TIMEOUT_MS=5000
export DECK_ENGINE_WARN_MS=3000
export DECK_RECOMMEND_TIMEOUT_MS=8000
```

This enables per-request `op_id` logs around:

- request admission
- waiting for an engine pool slot
- entering/leaving each FFI call
- per-item progress inside batch recommend
- per-item lock wait / engine execution time inside batch recommend

## Project Structure

```
deck-service/
├── src/
│   ├── main.rs          # Axum router & server entry point
│   ├── lib.rs           # Library crate declaring the modules (used by main.rs and tests/)
│   ├── handlers.rs      # HTTP route handlers
│   ├── models.rs        # Request/response serde types
│   ├── bridge.rs        # Safe Rust wrapper around C FFI
│   ├── ffi.rs           # Raw unsafe extern "C" bindings
│   ├── state.rs         # Shared application state, EnginePool (reader/writer engine pool)
│   ├── userdata_cache.rs # Userdata payload LRU cache (bytes, idle TTL, region tags)
│   ├── content_encoding.rs # zstd HTTP content-coding middleware
│   ├── registry.rs      # Master registry client (manifest, blobs, music metas)
│   ├── masterdata.rs    # Legacy masterdata directory resolution (deprecated path)
│   ├── masterdata_audit.rs # Master data key checks (required, key tables, optional)
│   └── error.rs         # AppError → HTTP response mapping
├── cpp_bridge/
│   ├── deck_recommend_c.h    # C API header
│   ├── deck_recommend_c.cpp  # C bridge implementation (yyjson)
│   └── auto_score_policy.h   # Finale AUTO score coefficient policy
├── tests/               # Bridge/engine integration tests + C test harness
├── scripts/             # prepare-cpp-engine.sh, ci-cpp-coverage.sh
├── build.rs             # Cargo glue: C++ source resolution, native or Zig build, link metadata
├── build.zig            # Zig build file for the C++ bridge/engine archive
├── cpp_sources.txt      # C++ engine source list shared by build tooling
├── cpp-engine.ref       # Pinned C++ engine commit (CI, releases, Docker)
├── Cargo.toml
├── Dockerfile
├── Dockerfile.runtime   # Runtime image from a prebuilt binary
└── _cpp_src/            # (gitignored) cloned Team Haruki C++ engine source
```

## License

LGPL-2.1 — see [LICENSE](LICENSE).

## Credits

- [xfl03/sekai-calculator](https://github.com/xfl03/sekai-calculator) — original algorithms and implementation
- [NeuraXmy/sekai-deck-recommend-cpp](https://github.com/NeuraXmy/sekai-deck-recommend-cpp) — C++ engine original implementation
- [Team-Haruki/sekai-deck-recommend-cpp](https://github.com/Team-Haruki/sekai-deck-recommend-cpp) — current C++ engine maintenance, Python package, and WebAssembly/npm target

## User data cache limits

The Rust replay cache uses LRU eviction, a byte budget and an idle TTL. Defaults:

- `DECK_USERDATA_CACHE_MAX_BYTES=268435456` (256 MiB, including estimated entry metadata).
- `DECK_USERDATA_CACHE_MAX_ENTRIES=128`.
- `DECK_USERDATA_CACHE_TTL_SECONDS=1800` (30 minutes since the last cache access).

Idle entries are removed on access and by a 60-second sweep. Each payload is limited to 32 MiB; compressed protocol decoding is limited to 64 MiB. Cache eviction leaves in-flight `Arc` references valid, so these limits describe retained cache data, not total process RSS. Each engine tracks at most 64 loaded hashes, matching the C++ cache capacity. The C++ caches (one per engine plus a process-wide one) are also bounded to about 512 MiB of parsed user data each; if they drop a hash an engine still tracks, the service replays the payload from this cache and retries once.

`GET /cache/stats` reports counts, estimated bytes, limits and evictions, without payloads or user hashes. An expired or evicted hash returns `User data not found for userdata_hash`; clients must upload the snapshot again before retrying. Haruki Cloud handles this automatically.


### Finale AUTO scoring

The bridge also loads optional `ingameNoteJudges` masterdata. During each region's real finale
events' `[startAt, aggregateAt)` windows, AUTO and challenge AUTO recommendations
use the `ingameNoteJadgeType: "auto"` score coefficient. Both auto base and skill
music-meta values are scaled from their ordinary 0.7 baseline in a request-local
copy. Manual play is unchanged; each region uses its own masterdata and event windows. After the event ends, the
ordinary values return even if masterdata has not yet refreshed. Missing data
also retains ordinary scoring. Each boosted result deck carries
`limited_auto_score_coefficient`, allowing callers to label the actual result.
