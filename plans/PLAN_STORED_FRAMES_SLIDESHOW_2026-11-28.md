# Stored frames + slideshow — spec and plan

**Status:** proposed, 2026-11-28. Design only; no implementation is in this document.

**Companion plan:** [PLAN_SD_CARD_BACKEND_2026-11-28.md](PLAN_SD_CARD_BACKEND_2026-11-28.md) adds
an SD card as a storage backend. It depends on this plan; this plan does not depend on it.

**Goal:** a device shows a rotating set of images with no host connected. The images are put on
the device through the OpenDisplay API and kept on storage the boards already have.

**Recommendation in one paragraph:** store the **panel-ready byte stream** (option A below) in a
small self-describing container, written through a new `od_hal_fs` seam, and run the slideshow
from the **action table** with one new trigger (`TIMER`) and one new effect (`DISPLAY_NEXT`).
Ship the slideshow first on the slot store that already exists (phase 0, no filesystem at all),
then add the filesystem store on ESP32's unused internal flash partition. Do **not** build
on-device JPEG/PNG decoding and dithering in the first release; § 3 says why and § 9 keeps a
gated slot for it.

---

## 1. What already exists (and changes the shape of the work)

| Piece | Where | What it gives | What it lacks for this feature |
|---|---|---|---|
| Image store, fixed slots in raw SPI NOR | `shared/core/od_imgstore.c`, `od_flash_nor.c`; opcodes `0x0047`–`0x004B` | Upload once (`CMD_FLASH_PRELOAD` diverts the next `0x0070`), display later (`CMD_FLASH_DISPLAY`), CRC-32 digest, torn-write guard, geometry-bound | ≤ 32 slots, one fixed slot size, stores inflated frames only, no filesystem, **not on ESP32** (`OD_CAP_IMGSTORE` is BG22 + Nordic) |
| Action table `0xB2` | `shared/core/od_action.c`; `0x004C`/`0x004D` | Trigger → effect sequences run locally; `OD_ACTION_EFF_DISPLAY_SLOT` already shows a stored image on a button, NFC, temperature or host trigger. On BG22 and ESP32 | **No timer trigger, no "next image" effect** — exactly the two things a slideshow needs |
| Transfer plane | `od_xfer*.c`, `od_pipe.c`, `od_zlib_pump.c` | Shared wire parsing, SACK, inflate, encryption for `0x0070` / `0x0080` uploads | The sink is the panel or a slot; a file sink is new |
| ESP32 partition tables | `targets/esp32-idf/partitions/*.csv` | A `spiffs` data partition nothing uses: 3.4 MB on the 16 MB table | — |
| Timer deep sleep | `SystemConfig.deep_sleep_time_seconds`, `targets/esp32-idf/src/main.cpp` | ESP32 timer wake exists | The action table's `BOOT` does not fire on a deep-sleep wake; there is no "why did I wake" input to the runner |

Two consequences:

1. **A slideshow does not need a filesystem.** Timer trigger + next effect over the existing slot
   store is a small change and delivers the user-visible feature on BG22 and the XIAO nRF52840.
2. **The filesystem buys capacity, variable-size and compressed files, and ESP32 support** — not
   the slideshow itself. The plan is ordered accordingly.

One thing to fix before any protocol work: `shared/protocol/*.h` is described as a byte-for-byte
copy of `../opendisplay-protocol`, but upstream `main` (`1080d79`, 2026-09-03) has no `0x0047`
family at all — the vendored copy carries 2.4–2.7. The content appears to live on upstream
feature branches (`feat/firmware-3.0-sync`, `feat/frame-layout`, …). Every enum and opcode
proposed here has to land upstream first, so which upstream branch is canonical must be settled
(§ 11, decision D0).

## 2. Requirements

**Must**

- R1. Images are added, listed, removed and shown through OpenDisplay commands, session-gated
  like every other command, over the existing transports.
- R2. Stored on flash under a filesystem, behind one target seam that other backends (an SD
  card, in the companion plan) implement without touching the store.
- R3. A slideshow runs with no host: interval, order, manual next/previous on a button.
- R4. Survives power loss at any point: a half-written image is never displayed and never blocks
  the store.
- R5. A stored image is only shown on the panel it was rendered for.
- R6. `shared/` stays plain C with no vendor headers; a target without storage pays nothing
  (decisions 1 and 9). BG22 is not asked to host a filesystem.
- R7. Battery devices: storage is powered only while it is being read or written.

**Should**

- R8. Compressed storage, so capacity and upload time track the compressed size.
- R9. One host-side model for both stores (slots and files).
- R10. **The file format is fixed here with removable media in mind**: a file is self-describing
  and valid with no device-side state, so a file written by a PC is as good as one uploaded.
  The companion plan relies on this and must not need a format change.

**Out of scope for this plan**

- SD cards and anything specific to removable media (companion plan).
- Encryption at rest, USB mass-storage exposure, WiFi pull, animation / partial-update
  sequences.
- Anything on `telink-tlsr`.

## 3. Options for what is stored

### A. Panel-ready byte stream (the proposed mechanism)

The host renders, dithers and packs exactly as it does for a live upload; the device records the
bytes and replays them later.

| Pros | Cons |
|---|---|
| One renderer. The stored slide is bit-identical to the same image pushed live; no second dithering implementation to keep in parity with `epaper-dithering` | Files are bound to one panel: geometry, colour scheme, frame layout fields, and for multi-pass modes the drive mode. Change the panel and the library must be re-rendered by a host |
| Works for every scheme and layout the firmware can already display, including multi-pass drive modes and the 2.5 frame-layout quirks, with no new device code per scheme | Files are not viewable or producible with ordinary tools; sideloading needs an OpenDisplay tool on the PC |
| No new RAM class. Display is "replay a recorded upload" through code that exists | Dithered photographs compress poorly (noise): expect roughly 1.3–2× from zlib, far less than JPEG achieves on the source photo |
| Display cost is a file read plus the existing inflate — no decode or dither time before the refresh | Host must be present to add content; the device cannot accept an arbitrary image from a phone gallery without the host library |
| Fits BG22-class parts (it is what `od_imgstore` already does) | A change to host-side dithering or calibration does not reach slides already stored |
| Small parser attack surface: a fixed header and the existing inflater | |

### B. JPEG / PNG stored, decoded and dithered on device

| Pros | Cons |
|---|---|
| Files are panel-independent: one library works after a panel swap or on a different device | A second dithering implementation. Host quality comes from measured palettes, perceptual colour distance and tone mapping in `epaper-dithering`; a device port either diverges visibly from live uploads or imports that library's whole test burden into C |
| Sideload is trivial — copy photos to the storage | RAM: a decoder (a few KB for a minimal baseline JPEG decoder up to ~50 KB for a full PNG decoder with a 32 KB inflate window) plus error-diffusion rows of `width × 3 × int16` (≈ 4.8 KB per row at 800 px; two rows for PNG, a 16-row strip of pixels for JPEG block output). Impossible on BG22, tight but feasible on nRF52840, comfortable only on ESP32 |
| JPEG photos are several times smaller than a compressed dithered frame, so BLE upload is faster and NOR holds more | Planar and non-linear panels cannot be fed row-by-row: BWR needs two planes in sequence, split / column-major layouts need another order. That forces a full frame buffer (PSRAM), a second decode pass, or spooling the result to a temp file |
| No host needed to re-render after a calibration change | Multi-pass drive modes (BWRY16, Spectra 6 multi-pass) need per-pass frames from a palette of pass codes — a large piece of host logic to port |
| | Scaling, cropping, rotation and EXIF orientation become device problems, or the host must pre-size anyway (which removes most of the "no host tool" benefit) |
| | New untrusted-input parsers (JPEG, PNG, inflate with 32 KB window); needs fuzzing and hard resource bounds |
| | Seconds of CPU before each refresh on battery; JPEG artefacts on text and line art; progressive JPEG is unsupported by the small decoders |

### C. Hybrid: accept JPEG/PNG, transcode once to a panel-ready file

Decode + dither at ingest (or first display), cache the result in format A, display from the
cache. One display path; the planar/non-linear problem is solved by writing the packed frame to
a file instead of the panel. Costs the same decoder/dither code and parity problem as B, plus
double storage. This is the only sane shape for B and is what § 9 reserves.

### D. Indexed PNG, already dithered by the host

Device decodes only and maps palette index → panel code. Viewable on a PC and producible with
ordinary tools that can write a fixed-palette PNG. But it is option A in a more expensive
container: a PNG decoder and normally a 32 KB inflate window, palette-to-code matching rules, and
the device must still pack for the panel layout.

### E. Pre-dithered BMP

The simplest sideload format: uncompressed, a trivial reader, exact-colour match to panel codes.
Files are large (≈ 1.15 MB for 800×480 at 24 bpp), so it only makes sense on an SD card — it is
considered in the companion plan, not here.

### Recommendation

**A**, in a container (§ 5.2) whose `format` field leaves room for C/D/E. The parity argument
decides it: this project already owns a host dithering library and treats "same image, same
glass" as a contract. B's real advantages — panel independence and sideload — are better served
by host tooling than by a second renderer in firmware.

### Prior art (web survey, 2026-11-28)

Several vendor sites were unreachable during the survey, so rows marked † rest on search
snippets rather than the primary page.

| Firmware | Stored format | Filesystem | Who dithers | Slideshow |
|---|---|---|---|---|
| Waveshare PhotoPainter † | Pre-dithered 24-bit BMP at panel size | FAT32 SD | Host (vendor batch tool) | RTC alarm; sorted names, or a user-written `fileList.txt` |
| `aitjcize/esp32-photoframe` (PhotoPainter, Seeed reTerminal E1002, XIAO boards) | Default `.epdgz`: compressed 4 bpp panel-ready, adopted "to avoid on-device processing"; BMP/PNG/JPG also accepted | FAT32 SD, littlefs on internal flash | Both — device Floyd–Steinberg against a measured palette, and a host tool | Deep-sleep timer + button |
| Seeed reTerminal E1001/E1002 Arduino example † | JPEG/BMP/PNG | SD | Device | not verified |
| Inkplate | BMP/JPEG/PNG | FAT32 SD | Device (choice of four diffusion kernels) | Deep-sleep timer; index in RTC memory |
| OpenEPaperLink tags | Raw panel planes, zlib or G5 compressed, checksummed 4 KB blocks | none (raw SPI EEPROM) | Access point | Radio-off slideshow mode at fixed intervals, ~10 µA average at 30 min; forced full refresh every 15 images |
| TRMNL | Server-rendered PNG/BMP at panel size | SPIFFS / littlefs, current image only | Server | Server owns playlist and interval |

What this says about the choice:

- **Compressed panel-ready frames are the strongest precedent**, and the one project that started
  with device-side decoding (`esp32-photoframe`) moved its default to them.
- Every PNG decoder surveyed needs ~45–48 KB because of the 32 KB inflate window. Small JPEG
  decoders need 3–20 KB but emit 8- or 16-row blocks, so error diffusion needs a 16-row strip,
  not two rows. None decodes progressive JPEG.
- The only timing found for device dithering: Inkplate 6COLOR (600×448, ESP32, MicroPython) at
  roughly 3 s plain vs 14 s dithered for a JPEG †. No published figure for six-colour 800×480 in
  C on an S3, and no published quality comparison of host vs device dithering.

Two ideas taken from this into § 5.4: OpenEPaperLink's periodic forced full refresh, and its
radio-off slideshow mode (recorded as a later option, not v1).

## 4. Other options worth naming

| Option | What it is | Verdict |
|---|---|---|
| **G. Slideshow on the existing slot store** | Add `TIMER` + `DISPLAY_NEXT` to the action table; no filesystem | **Do first (phase 0).** Smallest change that ships the feature; works on BG22 |
| **F. No local storage: device pulls the next frame** | On a timer wake the device fetches one frame over WiFi/LAN | Out of scope: the WiFi/LAN transport has never been hardware-verified here. Revisit after it is |
| **H. USB mass storage** | Expose the storage to a PC over USB for drag-and-drop | Later. Conflicts with the nRF52840 VBUS-gated USB work and needs FAT even on NOR |
| **J. Delta / partial slides** | Store partial-update regions between slides | Not now; non-linear layouts lose partial updates anyway (decision 16) |

## 5. Specification

### 5.1 Layering

```
host ──0x0070/0x0080 upload──▶ od_xfer / od_pipe ──sink──▶ panel | slot (od_imgstore) | file (od_media)
host ──MEDIA_* commands─────▶ od_cmd_media.c ──▶ od_media.c ──▶ od_hal_fs.h ──▶ target
action table (TIMER, BUTTON…) ──DISPLAY_NEXT──▶ od_slideshow.c ──▶ od_media / od_imgstore ──▶ display seam
```

- **`shared/hal/od_hal_fs.h`** (new): the only way `shared/` touches a filesystem. Link-time
  `extern` C functions, no function pointers (decision 2):
  `mount / unmount / statvfs / open / read / write / sync / close / remove / rename / opendir /
  readdir / closedir`, small integer handles, at most 2 open files, errors as an enum. Targets
  implement it over ESP-IDF VFS or Zephyr `fs_*`. A host fake (RAM-backed, with power-cut
  injection at every write) lives in `tests/host/`.
  **This is the whole contract between the two plans**: nothing above it may know which medium
  is underneath, and it must not assume the medium is always present (mount can fail, and any
  call can return "gone").
- **`shared/core/od_media.c`** (new, tier `APP_MEDIA`): container read/write, atomic commit,
  enumeration, geometry check, digest, quota. Plain C, `od_span_t` views, single-exit +
  `goto cleanup` wherever a file handle is held (decision 1).
- **`shared/core/od_cmd_media.c`** (new): the wire handlers. Compiles to nothing unless
  `OD_CAP_MEDIA`.
- **`shared/core/od_slideshow.c`** (new, small): cursor + "next" over an abstract source, so the
  same code advances slots (`od_imgstore`) and files (`od_media`).
- **`OD_CAP_MEDIA`** in `od_caps.h`, default 0. Unrouted opcodes stay silent, as for the other
  default-off capabilities. `OD_CAP_SLIDESHOW` defaults to `OD_CAP_IMGSTORE || OD_CAP_MEDIA`.

### 5.2 Container file (`.odf`)

One file per image. 48-byte little-endian header, `_Static_assert`ed, then the payload.

| Off | Size | Field | Notes |
|---|---|---|---|
| 0 | 4 | magic `"ODF1"` | |
| 4 | 1 | header_len | 48; a longer header is accepted, unknown tail ignored |
| 5 | 1 | format | 0 = panel-ready frame. 1..n reserved (BMP, indexed PNG, JPEG) |
| 6 | 1 | encoding | 0 = raw, 1 = zlib stream exactly as received on the wire |
| 7 | 1 | flags | bit0 = multi-pass drive-mode frame; rest 0 |
| 8 | 2+2 | width, height | |
| 12 | 1 | colour_scheme | |
| 13 | 1 | drive_mode | 0xFF = stock full refresh; else the `0x0085` mode it was uploaded for |
| 14 | 2 | reserved | 0 |
| 16 | 4 | geometry_hash | over width, height, scheme and the 2.5 frame-layout fields |
| 20 | 4 | stored_len | payload bytes in the file |
| 24 | 4 | raw_len | inflated length; must equal the panel's frame size |
| 28 | 4 | crc_stored | CRC-32/ISO-HDLC over the stored payload |
| 32 | 4 | crc_raw | CRC-32 over the inflated frame — same DIGEST definition as the slot store, so a host predicts one value for both stores |
| 36 | 4 | etag | host-chosen, 0 = none |
| 40 | 8 | reserved | 0 |

Rules:

- **Stored compressed.** The wire bytes are written as they arrive and inflated at display time
  by the existing pump. `crc_raw` is computed by inflating to a null sink while writing (no
  frame buffer), so a file that commits is known to inflate to exactly `raw_len` bytes.
- **Path:** `/od/NNNNN.odf`, a 16-bit decimal id. No host-supplied names: no long-filename
  support needed on any filesystem, no path traversal, no charset rules. `0xFFFF` is "all /
  none".
- **Atomic commit:** write `NNNNN.tmp`, sync, close, rename over the final name. Mount sweeps
  `*.tmp`. Display re-validates the header and never trusts the directory entry alone.
- **Refuse, never truncate:** an upload that would exceed free space (keeping a reserve) is
  NACKed at START with nothing written.
- A file whose `geometry_hash` does not match the configured display is listed (with a
  "foreign" flag) but never displayed and skipped by the slideshow. Unlike the slot store, a
  panel change does not wipe the library.
- **No device-side index.** The directory plus the headers are the whole truth, so a file
  written by anything else is indistinguishable from an uploaded one (R10).

### 5.3 Wire commands

Provisional family `0x0090`–`0x0095` (free in the vendored header; final values are assigned in
`../opendisplay-protocol`). Ordinary `[status][echo][data]` framing, session-gated, none
plaintext-exempt. Unlike the `0x0047` family, NACKs carry a one-byte reason from a small
`OD_ERR_MEDIA_*` namespace — "not mounted", "full", "busy" and "foreign geometry" need different
host reactions.

| Opcode | Name | Request → response |
|---|---|---|
| 0x0090 | `CMD_MEDIA_INFO` | → backend id, mounted, capacity and free in KiB, file count, max id, supported `format` bitmap, slideshow cursor id, store generation counter |
| 0x0091 | `CMD_MEDIA_LIST` | `[start_id:2]` → up to N records `[id:2][flags:1][stored_len:4][crc_raw:4]`, plus `next_id` (0xFFFF = end). Paged so one reply fits a frame |
| 0x0092 | `CMD_MEDIA_STAT` | `[id:2]` → the header fields |
| 0x0093 | `CMD_MEDIA_PUT` | `[id:2][etag:4]` → arms a one-shot divert, exactly like `CMD_FLASH_PRELOAD`: the next full-frame upload (`0x0070`, `0x0080` PIPE, `0x0085` drive write) is recorded to that id instead of driving the panel. Completion is reported on the upload's own END notification |
| 0x0094 | `CMD_MEDIA_DELETE` | `[id:2]`, `0xFFFF` = all → ACK when removed |
| 0x0095 | `CMD_MEDIA_DISPLAY` | `[id:2]` → queued, same single-pending queue as `0x004B` |

`0x0096` is left free for the companion plan's `CMD_MEDIA_FORMAT`. The `backend` byte in `INFO`
is an enum so a later backend is a new value, not a new reply shape.

Deliberate choices:

- **Upload reuses the transfer plane.** No new data plane, so SACK, PIPE windows, inflate and
  encryption are untouched and "no target owns wire parsing" stays true. The divert is a third
  sink beside panel and slot.
- **No generic file read/write in v1.** A general blob plane is only needed for JPEG/PNG (§ 9)
  and is a separate, larger security review.
- `CMD_READ_IDENT` gains a flag bit "media store present" so a host can tell before probing
  silent opcodes.
- Optional later: the BG22 slot store answers the same `MEDIA_*` family with id = slot index
  (R9). Not required for the first release; `0x0047`–`0x004B` stay as they are.

### 5.4 Slideshow

Extend the action table rather than add a slideshow config packet — the table exists so that
the next "device does X by itself" request costs an enum value, not a struct.

- **`OD_ACTION_TRIG_TIMER` = 8.** `trigger_arg` = period in minutes, 1..65535 (≈ 45 days); 0 is
  inactive. Fires on the period boundary whether the device was awake or woke for it.
- **`OD_ACTION_EFF_DISPLAY_NEXT` = 5.** `arg0` = 0 next, 1 previous, 2 random, 3 first;
  `arg1` = source, 0 slot store, 1 media store. Skips entries that are not displayable; silently
  does nothing on an empty store (as `DISPLAY_SLOT` does when its request would NACK).

Readers that do not know either value already count the entry as inactive, so the addition is a
MINOR protocol change. A typical table: `TIMER 60 → DISPLAY_NEXT`, `BUTTON 1 → DISPLAY_NEXT`,
`BUTTON 2 → DISPLAY_NEXT previous`.

- **Order** in v1 is ascending id; the host controls it by choosing ids. An explicit playlist
  with per-slide durations is a later addition (a `/od/playlist.bin` of ids), not needed to ship.
- **Cursor** survives sleep without wearing flash: ESP32 RTC memory, Nordic retained RAM /
  plain RAM (it idles system-on), BG22 RAM in EM2. Lost on a cold boot, where it restarts at the
  first id. Reported in `CMD_MEDIA_INFO`.
- **Wake plumbing (ESP32):** the timer wake must reach the action runner as a `TIMER` event, and
  the device must sleep for `min(deep_sleep_time_seconds, time to next slide)`. A slide wake
  still opens the normal advertising window so a host can reach the device; it does not extend
  `min_wake_time_seconds`.
- **Refresh hygiene:** slides are full refreshes. If a later revision lets a slide use a fast
  drive mode, the runner forces a stock full refresh every N slides, as OpenEPaperLink does.
- **Later option:** a radio-off slideshow mode (no advertising between slides) for maximum
  battery life. Not v1 — a device that cannot be reached needs a physical way back.
- **Interlocks:** a slide is skipped (not queued) while a transfer is in progress or the panel
  is busy, and the timer keeps its phase. A live upload from the host does not stop the
  slideshow; clearing the entry's ENABLED flag does. A store that is not mounted is an empty
  store.

### 5.5 Storage backends in this plan

| Backend | Filesystem | Targets | Notes |
|---|---|---|---|
| Raw slots (existing) | none | BG22, Nordic | Unchanged; phase 0 runs the slideshow on it |
| Internal flash partition | littlefs | ESP32 (rename the idle `spiffs` partition; 4 MB boards have little or none) | No extra hardware and no pin config — the first filesystem backend |
| External SPI NOR | littlefs | Nordic, where a board has a part to spare | Power-loss-safe, wear-levelled, ~1 µA in deep power-down |

- **On the XIAO nRF52840 the 2 MB NOR cannot be both a raw slot store and littlefs.** v1 leaves
  it as the slot store (it works and is hardware-exercised); converting it is decision D3.
- **RAM:** littlefs ≈ 2–4 KB with 256–512 B caches, sized by per-target constants with a
  documented floor; BG22 takes none of it.
- Config-named pins for an external part (extending `FlashConfig` `0x2B`) are specified in the
  companion plan, which needs them first; an external-NOR backend here uses that extension when
  it exists and board constants until then.

### 5.6 Capacity (raw frame; compressed dithered photos land around 50–75 % of this)

| Panel | Raw frame | 3.4 MB internal (ESP32 16 MB) | 2 MB NOR | 16 MB NOR |
|---|---|---|---|---|
| 2.6" BWRY 296×152 | 16.5 KB | ~200 | ~115 | ~950 |
| 4.2" BW 400×300 | 15 KB | ~220 | ~125 | ~1000 |
| 7.3" Spectra 6 800×480, 4 bpp | 192 KB | ~17 | ~9 | ~80 |
| 13.3" Spectra 6 1200×1600, 4 bpp | 960 KB | 3 | 1–2 | ~16 |

Small panels are well served by flash. Large colour panels are the case for the SD backend.

### 5.7 Failure handling and security

- Power loss mid-upload leaves a `.tmp` that mount removes. Power loss mid-rename leaves either
  the old or the new file; both validate or are skipped.
- Every size is bounded before use: `raw_len` must equal the panel frame size, `stored_len` the
  file size minus header, inflate output is capped at `raw_len`. Header parser and replay path
  get a fuzz target in `tools/check.sh`: file contents are treated as untrusted even on internal
  flash, so the store is already safe when a later backend lets files arrive without passing
  the session gate.
- File writes never run in a BLE callback; they run where the transfer pump runs, feed the
  watchdog, and apply back-pressure through the existing ACK/SACK flow (littlefs can stall on
  garbage collection).
- Factory reset / unclaim erases the media store, as `od_claim_app_nordic.c` does for the slot
  store today.

## 6. Phases

Each phase is independently revertable and ends with the full gate (`tools/check.sh --targets`)
plus its hardware rows in `docs/HARDWARE_VERIFICATION_CHECKLIST.md`.

| Phase | Scope | Targets | Exit criteria |
|---|---|---|---|
| **0. Slideshow on the slot store** | `TIMER` trigger, `DISPLAY_NEXT` effect, `od_slideshow.c`, cursor, timer service in each target's action adapter | BG22, Nordic `xiao_nrf52840` | Host tests for period, skip-when-busy, wrap, empty store. On glass: 3+ slots rotate unattended for 24 h; button next/previous; idle current unchanged between slides |
| **1. Seam and core** | `od_hal_fs.h`, `od_media.c`, container, atomic commit, RAM-FS fake with power-cut injection and "medium gone" injection, fuzz target, shared-boundary checks extended | host only | Power cut at every write index never yields a displayable corrupt file or a stuck store; ASan/UBSan clean |
| **2. Wire family + file sink** | `od_cmd_media.c`, divert sink in `od_xfer`, `READ_IDENT` bit, corpus vectors in `tests/vectors/dispatch.json`, experimental opcodes in `od_dispatch_ops.h` until upstream assigns them | host + ESP32 on the **internal partition** | Upload → list → display → delete on an ESP32-S3, plaintext and encrypted, raw and compressed, `0x0070` and PIPE. Slideshow via `DISPLAY_NEXT` source 1 across a deep-sleep cycle |
| **3. Nordic filesystem backend** | Zephyr `fs_*` adapter, littlefs on external NOR | A Nordic board with a NOR part to give to it | Same matrix; idle current row. Skipped, not faked, if no such board exists in the fleet |
| **4. Host** *(external follow-up — `py-opendisplay`, not this repo)* | `media put/list/delete/show`, slideshow table builder | — | Tracked in `FOLLOWUPS.md` |
| **5. On-device decode** *(optional, gated on D5)* | § 9 | ESP32-S3 with PSRAM only | Separate plan |

Phase 0 and phases 1–2 are independent and can run in parallel. **The companion SD plan can
start once phase 2 has passed on hardware.**

## 7. Files touched (expected)

- New: `shared/hal/od_hal_fs.h`; `shared/core/od_media.{c,h}`, `od_cmd_media.c`,
  `od_slideshow.{c,h}`; `targets/esp32-idf/hal/od_hal_fs_esp.c`;
  `targets/nordic-zephyr/src/od_hal_fs_zephyr.c` (phase 3); `tests/host/media_*_test.c`, an fs
  fake, a fuzz target.
- Changed: `shared/sources.cmake` (tier `APP_MEDIA`, never globbed), `od_caps.h`,
  `od_dispatch_ops.h`, `od_action.c` (+ each target's `od_action_app` adapter for the timer),
  `od_xfer.c` / `od_xfer_app.h` (third sink), ESP32 partition CSVs and board fragments,
  `tools/check.sh` (boundary patterns for `lfs.h`, `esp_vfs*`, `zephyr/fs/*`).
- Docs: `SHARED_API_DESIGN.md` (the new seam), `DIVERGENCE_MATRIX.md` (media store vs slot
  store), `HARDWARE_VERIFICATION_CHECKLIST.md` rows, `FOLLOWUPS.md` (upstream protocol and host
  work).
- Not touched: `shared/protocol/*.h` by hand — synced from upstream after it accepts the
  additions.

## 8. Risks

| Risk | Mitigation |
|---|---|
| Filesystem write stalls break transfer timing or trip the watchdog | Writes in pump context with watchdog feeds; measure worst-case stall in phase 2 before enabling PIPE into a file |
| littlefs on ESP-IDF is a managed component, not in-tree | Pin the version in the build; fall back to FAT + wear levelling (in-tree) if the dependency is unwanted — at the cost of power-loss safety |
| Two stores with two wire families confuse hosts | `READ_IDENT` bit + shared DIGEST definition now; fold the slot store behind `MEDIA_*` later (R9) |
| Timer drift across deep sleep | Acceptable for slideshows; state the tolerance instead of chasing it |
| Protocol additions stall upstream | Ship behind experimental opcodes with the capability off by default, as the `0x0047` family did |
| The seam bakes in "storage is always there" and the SD plan has to reopen it | "Medium gone" is in the seam's error enum and in the phase 1 fake from the start |

## 9. Reserved shape for on-device decode (not planned for delivery)

If decision D5 goes that way: ESP32-S3 with PSRAM only, behind `OD_CAP_MEDIA_DECODE`. Transcode
at ingest to format A (option C), never decode on the display path. Baseline JPEG and 8-bit PNG
at exactly the panel resolution — the host or the user sizes the image, the device does not
scale. Single-pass colour schemes only; multi-pass modes are refused. Needs a generic blob upload
plane, a C port of the palette/dither core with a differential test against `epaper-dithering`,
and fuzzing for both decoders. Estimated at more work than phases 0–2 together.

## 10. Verification summary

- Host: unit tests per module, fs fake with exhaustive power-cut injection, corpus vectors run
  through `od_dispatch_frame()` on all three profiles, fuzz targets, sanitizers.
- Target builds: all three families every phase (BG22 must be byte-identical when the capability
  is off, apart from phase 0).
- Hardware: rows per phase above; nothing is claimed verified without glass.

## 11. Decisions needed

| # | Question | Recommendation |
|---|---|---|
| D0 | Which `opendisplay-protocol` branch is canonical? Upstream `main` lacks everything from 2.4 on | Settle before phase 0 — both new enum values depend on it |
| D1 | Stored format | A (panel-ready stream), compressed as received |
| D2 | Slideshow lives in the action table (`TIMER` + `DISPLAY_NEXT`) or in a dedicated config packet? | Action table |
| D3 | XIAO nRF52840's 2 MB NOR: keep as raw slots, or convert to littlefs? | Keep slots in v1 |
| D4 | First filesystem backend: ESP32 internal partition? | Yes — it needs no new hardware |
| D5 | On-device JPEG/PNG? | No for now |
| D6 | Does a panel change wipe the file store (as it wipes the slot store)? | No — mark foreign files, never show them |
