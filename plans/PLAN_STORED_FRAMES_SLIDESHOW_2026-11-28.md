# Stored frames + slideshow — spec and plan

**Status:** proposed, 2026-11-28. Design only; no implementation is in this document.

**Companion plan:** [PLAN_SD_CARD_BACKEND_2026-11-28.md](PLAN_SD_CARD_BACKEND_2026-11-28.md) adds
an SD card as a storage backend. It depends on this plan; this plan does not depend on it.

**Evidence base:** [REPORT_IMAGE_SLOT_STATE_2026-11-28.md](REPORT_IMAGE_SLOT_STATE_2026-11-28.md)
("the report") records what the existing image-slot code does, with file references. Where this
plan states a fact about existing code, the report is the source.

**Goal:** a device shows a rotating set of images with no host connected. The images are put on
the device through the OpenDisplay API and kept on storage the boards already have.

**Recommendation in one paragraph:** store the **panel-ready byte stream** (option A below) in a
small self-describing container, written through a new `od_hal_fs` seam, and run the slideshow
from the **action table** with two new triggers (`WAKE` for targets that deep-sleep, `TIMER` for
those that stay awake) and three new effects (`DISPLAY_NEXT`, `DISPLAY_PREV`, `DISPLAY_SHUFFLE`).
Ship the slideshow first on the slot store that already exists (phase 0, no filesystem at all),
then add the filesystem store on ESP32's internal flash partition and on the nRF54LM20A's
onboard NOR. **Target scope is BG22, nRF52840, both nRF54 boards and every ESP32 board**; § 5.5
says what each one gets. Do **not** build
on-device JPEG/PNG decoding and dithering in the first release; § 3 says why and § 9 keeps a
gated slot for it.

---

## 1. What already exists (and changes the shape of the work)

| Piece | Where | What it gives | What it lacks for this feature |
|---|---|---|---|
| Image store, fixed slots in raw SPI NOR | `shared/core/od_imgstore.c`, `od_flash_nor.c`; opcodes `0x0047`–`0x004B` | Upload once (`CMD_FLASH_PRELOAD` diverts the next `0x0070`), display later (`CMD_FLASH_DISPLAY`), CRC-32 digest, torn-write guard, geometry-bound | ≤ 32 slots, one fixed slot size, stores inflated frames only, no filesystem. **Only on BG22 and the XIAO nRF52840** — not on ESP32, and not on the nRF54 boards |
| Action table `0xB2` | `shared/core/od_action.c`; `0x004C`/`0x004D` | Trigger → effect sequences run locally; `OD_ACTION_EFF_DISPLAY_SLOT` already shows a stored image on a button, NFC, temperature or host trigger. Runs on BG22 and ESP32 | **No timer trigger, no "next image" effect.** **Not linked on any Nordic board**: the XIAO routes `0x004C`/`0x004D` and NACKs both |
| Transfer plane | `od_xfer*.c`, `od_pipe.c`, `od_zlib_pump.c` | Shared wire parsing, SACK, inflate, encryption for `0x0070` / `0x0080` uploads | The sink is the panel or a slot; a file sink is new |
| ESP32 partition tables | `targets/esp32-idf/partitions/*.csv` | A `spiffs` data partition nothing uses, on every board: 19.4 MB (32 MB boards), 3.4 MB (16 MB), 1.5 MB (8 MB), 128 KB (4 MB) | The 4 MB boards have room for a handful of small frames only |
| nRF54LM20A onboard NOR | `targets/nordic-zephyr/boards/seeed/xiao_nrf54lm20a/nrf54lm20a_cpuapp_common.dtsi` | An 8 MB PY25Q64HA on `spi00`, described as `jedec,spi-nor` | The node is `status = "disabled"`; nothing uses the part |
| nRF54L15 | `docs/HARDWARE_MATRIX.md` | 1428 KB RRAM, dual-slot MCUboot | **No external flash and no spare internal space** — nowhere to put frames today |
| Timer deep sleep | `SystemConfig.deep_sleep_time_seconds`, `targets/esp32-idf/src/main.cpp` | ESP32 timer wake exists | The action table's `BOOT` does not fire on a deep-sleep wake; there is no "why did I wake" input to the runner |

Two consequences:

1. **A slideshow does not need a filesystem.** Timer trigger + next effect over the existing slot
   store delivers the user-visible feature on BG22 directly, and on the XIAO nRF52840 once the
   action runner is linked there (phase 0b) — a prerequisite, not a detail.
2. **The filesystem buys capacity, variable-size and compressed files, and ESP32 and nRF54
   support** — not the slideshow itself. The plan is ordered accordingly.
3. **The slot path has defects that a slideshow would exercise daily** (report § 8): on BG22 a
   stored upload sets the displayed etag, a queued slot display is never cancelled by an upload,
   and the flash part is left awake after mount; on both targets erases block inside command
   handlers. Phase 0a fixes these before anything is built on top.
4. **The `0x0047`–`0x004D` family has no wire-corpus vectors and no handler tests.** The new
   family must not repeat that; phase 0a closes the existing gap first so there is a pattern to
   copy.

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
  sink beside panel and slot, on the pattern the slot store already uses: the arm is checked in
  the target's `begin_full`, which both `0x0070` and a PIPE full upload reach. (PIPE is therefore
  already diverted to a slot on Nordic today; the protocol header's "applies ONLY to 0x0070" is
  what is out of date, and is corrected upstream as a follow-up.) Diverting `0x0085` is new and
  needs the drive mode recorded in the container.
- **One pending display, as today**, but the queue is cancelled when an upload starts on every
  target, and a slideshow-initiated display that fails is counted and visible in
  `CMD_MEDIA_INFO` rather than silent.
- **No generic file read/write in v1.** A general blob plane is only needed for JPEG/PNG (§ 9)
  and is a separate, larger security review.
- `CMD_READ_IDENT` gains a flag bit "media store present" so a host can tell before probing
  silent opcodes.
- Optional later: the BG22 slot store answers the same `MEDIA_*` family with id = slot index
  (R9). Not required for the first release; `0x0047`–`0x004B` stay as they are.

### 5.4 Slideshow

Extend the action table rather than add a slideshow config packet — the table exists so that
the next "device does X by itself" request costs an enum value, not a struct.

- **Triggers:** two new ones for time and wake, one for a double press, and the existing
  remote and button triggers tightened up — "Triggers" below.
- **Three image effects** — `DISPLAY_NEXT` = 5, `DISPLAY_PREV` = 6, `DISPLAY_SHUFFLE` = 7 —
  "Image actions" below.

Readers that do not know a new value already count the entry as inactive, so every addition is a
MINOR protocol change.

#### Triggers

The device-local trigger set. Any trigger can start any effect sequence.

| Trigger | Value | Status | Fires when | `trigger_arg` (16 bits) |
|---|---|---|---|---|
| **Time** — `OD_ACTION_TRIG_TIMER` | 8 | new | A period elapses | Period in minutes, 1..65535 (≈ 45 days). 0 = inactive |
| **Wake** — `OD_ACTION_TRIG_WAKE` | 9 | new | The device comes out of deep sleep | Low byte = wake-reason mask (bit0 timer, bit1 button, bit2 other; 0 = any). High byte = divider N: every Nth matching wake (0, 1 = every wake) |
| **Remote** — `OD_ACTION_TRIG_HOST` | 5 | exists | A host sends `CMD_ACTION_FIRE` (`0x004D`) | Remote id 1..253 to match; 0 = any id |
| **Button press** — `OD_ACTION_TRIG_BUTTON_PRESS` | 2 | exists | A button is pressed once | Button bit `1 << button_id`; 0 = any button |
| **Button double press** — `OD_ACTION_TRIG_BUTTON_DOUBLE` | 10 | new | The same button is pressed twice within the window | Low byte = button bit, 0 = any. High byte = window in centiseconds; 0 = default 40 (400 ms) |

Unchanged and not part of this proposal: `BOOT`, `NFC_FIELD`, `TEMP_ENTER`, `TEMP_EXIT`.
`BUTTON_LONG` (3) stays reserved — a long press already means power-off on latched boards.

**Time**

- Periodic, phase-locked: the next firing is one period after the previous *due* time, not
  after the previous sequence finished, so a 20-second refresh does not stretch a 60-minute
  period to 60 minutes 20 seconds.
- Phase starts when the table is loaded (boot or config write). There is no wall clock on these
  devices, so "at 08:00" is not expressible; that needs a host.
- If the device was busy or asleep through one or more periods, it fires **once** when it can
  and realigns. Missed periods are not replayed.
- At most 4 enabled `TIMER` entries; more load as inactive. Each keeps its own period.
- Minutes, not seconds: a refresh takes 15–30 s, and a table must be judgeable by inspection.
- How each target keeps the time across its sleep mode is in the table further down.

**Wake**

- Fires once per wake from deep sleep, never on a cold boot or reset (`BOOT` covers those).
  The two are mutually exclusive on every target.
- The divider counts matching wakes and survives sleep alongside the image cursor.
- Loads as inactive on a target that never deep-sleeps.
- Full rules under "Two ways to drive a rotation" below.

**Remote**

- "Remote" means a connected, authenticated host firing `CMD_ACTION_FIRE` with a one-byte id.
  The id is the table's own numbering — in effect up to 253 remote buttons. A phone app, a home
  automation rule or a script can each be given an id.
- Already implemented on BG22 and ESP32; arrives on Nordic with phase 0b.
- Two fixes to today's behaviour: the ACK still means "recorded", but a remote trigger that
  arrives while a sequence is running is **held, not dropped** (pending rules below); and ids
  254 and 255 are refused at load, because their ACK frames collide with the session gate's
  refusal frames (protocol header, `0x004D` `@collision`).
- A remote trigger with no connection — a broadcast, an IR or sub-GHz remote — is out of scope.
  A physical remote is a button.

**Button press and double press**

- One shared gesture classifier in `shared/core` takes raw press edges with timestamps from
  each target and emits `PRESS` or `DOUBLE`. Targets keep their own debounce and pin handling.
- **A single press is only delayed where it has to be.** If no enabled `BUTTON_DOUBLE` entry
  matches a button, its press fires at once, exactly as today. If one does, the press is held
  for that entry's window: a second press inside it fires `DOUBLE` and no `PRESS`; otherwise
  `PRESS` fires when the window closes. So a table without double-press entries has no added
  latency, and one with them costs up to 400 ms on those buttons only.
- A double press never also fires a single press. A third press inside the window starts a new
  gesture.
- Both presses must be on the same button. Chords (two buttons at once) are not a gesture.
- `BUTTON_PRESS` matching: the code matches by mask and the protocol text says equality
  (report § 8). This proposal fixes it as **one button per entry, or 0 for any**, and corrects
  whichever side disagrees.
- **Across a deep-sleep wake only a single press can be recognised.** The press that wakes the
  device is delivered as one `BUTTON_PRESS` (ESP32 already synthesises this click); the device
  is not running to time a second one. A table that needs double press on a sleeping device
  should not rely on it for the first gesture after a wake.
- **A button wake fires one trigger, not two.** If an enabled `BUTTON_PRESS` entry matches the
  waking button, that entry runs and `WAKE (button)` is not raised; otherwise `WAKE (button)`
  is. Without this rule a table holding both would advance two images on one press.

**When triggers collide**

Today a trigger that arrives while a sequence is running is dropped, and one pending trigger
replaces another. For this set that is replaced by:

- One pending flag per trigger class, so nothing is silently lost to an LED sequence or to a
  20-second refresh.
- Served when the runner goes idle, in this order: button, remote, wake, time — a person
  waiting beats a schedule.
- Coalesced within a class: three button presses during one refresh are one pending press;
  two elapsed periods are one firing.
- Still only the first enabled matching entry runs per trigger, as now.

**Where each trigger works**

| Target | Time | Wake | Remote | Button / double |
|---|---|---|---|---|
| ESP32 | yes | yes (timer deep sleep, button wake) | yes | yes; single only on the waking press |
| BG22 | yes, in EM2 | yes (EM4) | yes | yes; single only on the waking press |
| nRF52840, nRF54 | yes | inactive — these idle awake | after phase 0b | after phase 0b, on boards with buttons configured |

`CMD_ACTION_INFO` already reports active / inactive counts and the last trigger; it gains a
per-class pending and dropped count so a table can be debugged without a camera.

#### Image actions

Three device-local effects, usable from any trigger (wake, timer, button, NFC, temperature,
host). All three act on one shared **cursor**: the image the device last showed from its store.

| Effect | Value | Shows |
|---|---|---|
| `OD_ACTION_EFF_DISPLAY_NEXT` | 5 | The playable image after the cursor; **after the last, the first** |
| `OD_ACTION_EFF_DISPLAY_PREV` | 6 | The playable image before the cursor; **before the first, the last** |
| `OD_ACTION_EFF_DISPLAY_SHUFFLE` | 7 | **Shuffle**: a random playable image not yet shown this round, so every image appears once before any repeats |

Arguments, the same for all three:

- `arg0` — flags. bit0 `RESTART`: ignore the cursor; `NEXT` shows the first image, `PREV` the
  last, `SHUFFLE` starts a new round. Other bits 0.
- `arg1` — source: 0 = slot store, 1 = media store. A source this build does not have makes
  the entry inactive at load, like `DISPLAY_SLOT` on ESP32 today.

Three separate effect values rather than one effect with a mode byte: a table reads as what it
does, each is independently "known or inactive" to an older reader, and `arg0` stays free.

**The playable set** is every image in the source that could be displayed right now: VALID,
and rendered for the configured panel. It is ordered by slot index / file id, ascending. It is
evaluated when the effect runs, not cached, so an upload or delete takes effect on the next
step with no extra command. Empty slots, torn writes and foreign-geometry files are simply not
in the set — they are stepped over, never shown and never an error.

**Rules**

| Case | Behaviour |
|---|---|
| Wrap | `NEXT` from the last playable image goes to the first; `PREV` from the first goes to the last. Always, with no option to stop at the ends |
| Empty set | The effect does nothing and the sequence continues, as `DISPLAY_SLOT` does when its request would be refused. Counted in a "skipped" statistic |
| One image | `NEXT` and `PREV` re-show it only if it is not what the glass already shows; otherwise nothing is drawn — no pointless 20-second refresh. `SHUFFLE` likewise |
| No cursor yet (cold boot, store just mounted) | `NEXT` shows the first image, `PREV` the last, `SHUFFLE` any |
| Cursor's image was deleted or replaced | The cursor keeps its *position*: `NEXT` goes to the first playable image with a higher index, `PREV` to the first with a lower one, wrapping. Nothing jumps back to the start |
| Host pushes a live image to the panel | Cursor unchanged. The next `NEXT` continues from where the rotation was, so a temporary notice does not reset a slideshow |
| Host shows a stored image by command (`0x004B` / `CMD_MEDIA_DISPLAY`) or a `DISPLAY_SLOT` effect runs | Cursor moves to that image, so `NEXT` / `PREV` continue from what is on the glass |
| Transfer in progress, panel busy, or a display already queued | The step is skipped and the cursor does **not** advance |
| The display fails after being queued | The cursor has already moved; the next step carries on. The failure is counted |
| Two sources (slots and files) on one device | One cursor per source; an effect only moves the cursor of the source it names |

**Shuffle**

The effect is named `DISPLAY_SHUFFLE`, not `DISPLAY_RANDOM`, because the name is the guarantee:
every image once before any repeats. There is no separate plain-random effect.

`DISPLAY_SHUFFLE` shows every playable image once, in random order, before any image repeats.
Plain random was rejected: over 20 images it needs about 72 picks on average to show them all,
and repeats some three or four times first — on a display that changes hourly, an image can go
unseen for days and the streaks look like a fault.

- **Implemented** as `shared/core/od_shuffle.h` (header-only, caller-owned mask, random value
  passed in) with `tests/host/shuffle_test.c`. Nothing calls it yet.
- **State is a "shown this round" bitmask**, one bit per image, beside the cursor. No order is
  stored: each step picks uniformly among playable images whose bit is clear, sets the bit and
  moves the cursor there. When no playable image has a clear bit, the mask is cleared and a new
  round starts.
- **Mask size:** 32 bits for the slot store (its hard maximum). For the file store a
  per-target constant, `OD_SLIDESHOW_SHUFFLE_BITS`, default 256 (32 bytes), indexed by file id.
- **Fallback (a degraded mode of the same effect, not a second effect):** if any playable image has an id beyond the mask, or the target has nowhere
  sleep-safe to keep the mask, `DISPLAY_SHUFFLE` picks uniformly among all playable images
  except the current one. Which mode is in force is reported to the host; there is no flag to
  choose plain random on purpose.
- **Round boundary:** the first pick of a new round excludes the image currently shown, so the
  last image of one round is never the first of the next.
- **Added mid-round:** a new image has a clear bit, so it appears in the current round.
- **Deleted or replaced mid-round:** it leaves the playable set; its bit is cleared when the
  slot or id is rewritten, so a replacement counts as new.
- **`NEXT`, `PREV`, `DISPLAY_SLOT` and a host display command** set the bit of the image they
  show, so an image a person just stepped to is not immediately shuffled back in.
- **`RESTART` flag** on `DISPLAY_SHUFFLE` clears the mask and starts a new round.
- **Cold boot** loses the mask and starts a new round; a few early repeats are harmless.
- **Seeded from the target's hardware random source** (`od_hal_crypto_random`), not a fixed
  seed, so two identical devices do not show the same order.

**State**

- Per source: the cursor (index or id), whether the glass currently shows that image, and the
  shuffle mask.
  Kept where it survives the target's sleep (see "rotate on wake" below), lost on a cold boot.
- Visible to a host: cursor and the skipped / failed counts in `CMD_MEDIA_INFO` (and, for the
  slot store, appended to `CMD_ACTION_INFO`), so a host can tell what a device is showing
  without a camera.
- Exercisable without the physical trigger: a `HOST` entry with one of these effects, fired by
  `CMD_ACTION_FIRE` (`0x004D`). No new host command is needed for next / previous / shuffle.

**Typical tables**

- Two-button frame: `BUTTON 1 → DISPLAY_NEXT`, `BUTTON 2 → DISPLAY_PREV`.
- One-button frame: `BUTTON 1 → DISPLAY_NEXT`; `BOOT → DISPLAY_NEXT (restart)`.
- Shuffled photo frame: `WAKE (timer) → DISPLAY_SHUFFLE`, `WAKE (button) → DISPLAY_NEXT`.
- Tap to change: `NFC_FIELD → DISPLAY_SHUFFLE`.

#### Two ways to drive a rotation

| | **Rotate on wake** (`WAKE → DISPLAY_NEXT`) | **Rotate on a timer** (`TIMER → DISPLAY_NEXT`) |
|---|---|---|
| For | Targets that deep-sleep: ESP32 on battery, BG22 in EM4 | Targets that idle awake: nRF52840, nRF54; ESP32 on mains |
| Interval | The device's existing sleep period (`deep_sleep_time_seconds`), times the divider | Its own period, independent of sleep |
| Extra wakes | **None** — it rides the wake the device already makes to advertise | One per slide, unless it happens to line up with a sleep wake |
| Firmware needed | A wake-reason event and a cursor that survives sleep. No timekeeping, no "sleep until next slide" arithmetic | A per-target timer source and next-due bookkeeping (table below) |
| Button | A button wake can be in the mask, so "press to wake" is also "press for next slide" | Needs a separate `BUTTON_PRESS` entry |
| Weakness | Interval is only as fine as the sleep period; a device that never sleeps never rotates | More moving parts; fights the sleep policy on deep-sleeping targets |

**Rotate on wake is the default for deep-sleeping targets and is built first there**; `TIMER`
is the mechanism for always-on targets and for an interval that must differ from the sleep
period. Both can be in one table. Typical tables:

- Battery ESP32: `WAKE (timer, every wake) → DISPLAY_NEXT`, `WAKE (button) → DISPLAY_NEXT`.
- Sleep every 15 min, rotate hourly: `WAKE (timer, N = 4) → DISPLAY_NEXT`.
- nRF52840: `TIMER 60 → DISPLAY_NEXT`, `BUTTON 1 → DISPLAY_NEXT`, `BUTTON 2 → DISPLAY_PREV`.

Rules specific to rotate on wake:

- **`WAKE` is not `BOOT`.** A cold boot or reset fires `BOOT` only; a deep-sleep wake fires
  `WAKE` only. ESP32 already skips `BOOT` on a deep-sleep wake. BG22 today fires `BOOT` on an
  EM4 wake because that wake is a reset; it must tell the two apart from the reset cause so a
  table behaves the same on both targets.
- **The cursor and the divider count must survive the sleep.** ESP32: RTC memory, which the
  target already uses. BG22: EM4 keeps no ordinary RAM, so they go in EM4-retained backup
  storage (to be confirmed for this part) or NVM3; without that, rotate on wake on BG22 would
  show the first slide forever.
- **The slide is drawn early in the wake**, in parallel with the normal advertising window, so
  the refresh does not lengthen the time awake beyond what the panel needs. The device does not
  go back to sleep until the refresh has finished.
- **A host that connects during the wake wins**: if an upload starts before the slide is drawn,
  the slide is skipped for this wake and the cursor does not advance.
- **First boot shows the first slide** only if the table also has a `BOOT → DISPLAY_NEXT (restart)`
  entry; rotate on wake by itself changes nothing until the first sleep ends.
- A target that never deep-sleeps loads a `WAKE` entry as inactive, visible in
  `CMD_ACTION_INFO`.

- **Order** in v1 is ascending index / id; the host controls it by choosing them. An explicit playlist
  with per-slide durations is a later addition (a `/od/playlist.bin` of ids), not needed to ship.
- **Cursor** survives sleep without wearing flash: ESP32 RTC memory, Nordic retained RAM /
  plain RAM (it idles system-on), BG22 RAM in EM2. Lost on a cold boot, where it restarts at the
  first id. Reported in `CMD_MEDIA_INFO`.
- **The timer is owned by the target, not by the runner's step delays.** The runner loses all
  state across deep sleep and, on BG22, its delays only advance when something else wakes the
  superloop. So `TIMER` is an *event* each target raises from a wake source that survives its
  own sleep mode, and the next-due time lives beside the cursor:

  | Target | Sleep between slides | Timer source | Note |
  |---|---|---|---|
  | ESP32 | timer deep sleep | `esp_sleep` timer wake; sleep for `min(deep_sleep_time_seconds, time to next slide)` | The wake reason must reach the runner as `TIMER`. `BOOT` is already skipped on a deep-sleep wake |
  | BG22 | EM2 | `sl_sleeptimer` | `TIMER` does not run through EM4; a BG22 that uses EM4 rotates on wake instead |
  | nRF52840, nRF54 | system-on idle | kernel timer (RTC / GRTC) | RAM is retained, so cursor and phase survive |

  A slide wake still opens the normal advertising window so a host can reach the device; it
  does not extend `min_wake_time_seconds`.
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
| Raw slots (existing) | none | BG22, XIAO nRF52840 | Unchanged apart from the phase 0a fixes; phase 0c runs the slideshow on it |
| Internal flash partition | littlefs | every ESP32 board (rename the idle `spiffs` partition) | No extra hardware and no pin config — the first filesystem backend |
| Onboard SPI NOR | littlefs | XIAO nRF54LM20A (8 MB PY25Q64HA, Zephyr `jedec,spi-nor`) | Power-loss-safe, wear-levelled; the part must be put in deep power-down between uses |

What each target ends up with:

| Target | Store | Slideshow arrives in | Open point |
|---|---|---|---|
| BG22 | slot store (external NOR on config pins) | phase 0c | The shipped preset has no MISO pin, so the store is unmounted on stock units (report § 4) |
| XIAO nRF52840 | slot store (2 MB module flash) | phase 0c | Flash pins are hard-coded |
| ESP32, 8 / 16 / 32 MB boards | media store, 1.5 / 3.4 / 19.4 MB | phase 2 | — |
| ESP32, 4 MB boards (`c3-n4`, `c6-n4`, `esp32-n4`, `esp32-wrover-e-n4r8`, `s3-n4r2`) | media store, 128 KB | phase 2 | Enough for about 7 small mono frames and for no large colour frame. Growing it means shrinking the OTA slots — decision D8 |
| XIAO nRF54LM20A | media store, 8 MB | phase 3 | — |
| XIAO nRF54L15 | **none available** | blocked | No external flash, RRAM fully allocated. Needs an external part on config-named pins, or a repartition — decision D7 |

- **ESP32 has no `od_hal_spi` implementation**, so the slot store cannot simply be switched on
  there; the filesystem store is ESP32's only store in this plan. `DISPLAY_NEXT` therefore has
  nothing to show on ESP32 until phase 2, although the `TIMER` trigger works from phase 0.
- **On the XIAO nRF52840 the 2 MB NOR cannot be both a raw slot store and littlefs.** v1 leaves
  it as the slot store (it works and is hardware-exercised); converting it is decision D3.
- **nRF54 RRAM is not a candidate for frame storage** even where space could be found: it is the
  code and settings medium, and its write endurance is far below NOR's (to be confirmed from the
  datasheet before D7 is decided).
- **RAM:** littlefs ≈ 2–4 KB with 256–512 B caches, sized by per-target constants with a
  documented floor; BG22 takes none of it.
- Config-named pins for an external part (extending `FlashConfig` `0x2B`) are specified in the
  companion plan, which needs them first; an external-NOR backend here uses that extension when
  it exists and board constants until then.

### 5.6 Capacity (raw frame; compressed dithered photos land around 50–75 % of this)

| Panel | Raw frame | 128 KB (ESP32 4 MB) | 1.5 MB (ESP32 8 MB) | 2 MB NOR (nRF52840) | 3.4 MB (ESP32 16 MB) | 8 MB NOR (nRF54LM20A) | 19.4 MB (ESP32 32 MB) |
|---|---|---|---|---|---|---|---|
| 2.6" BWRY 296×152 | 16.5 KB | ~6 | ~85 | ~115 | ~200 | ~470 | ~1100 |
| 4.2" BW 400×300 | 15 KB | ~7 | ~95 | ~125 | ~220 | ~520 | ~1250 |
| 7.3" Spectra 6 800×480, 4 bpp | 192 KB | 0 | ~7 | ~9 | ~17 | ~40 | ~95 |
| 13.3" Spectra 6 1200×1600, 4 bpp | 960 KB | 0 | 1 | 1–2 | 3 | ~8 | ~19 |

Counts are approximate and ignore filesystem overhead.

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
| **0a. Slot-path prerequisites** | Fix the BG22 defects in report § 8 (displayed etag set by a stored upload; pending slot display not cancelled; flash left awake). Move slot erase out of the blocking `_sync` wrappers or feed the watchdog across it. Add wire-corpus vectors and handler tests for `0x0047`–`0x004D`. File the spec corrections upstream | BG22, XIAO nRF52840 | Host tests reproduce each defect, then pass. BG22 idle current with the store mounted. Checklist's stale temperature-chatter row re-run |
| **0b. Action runner on Nordic** | Link `APP_ACTION` and write the `od_action_app` adapter for `nordic-zephyr`, so `0x004C`/`0x004D` answer instead of NACKing | XIAO nRF52840, nRF54L15, nRF54LM20A | `ACTION_FIRE` → LED on all three boards; `DISPLAY_SLOT` on the nRF52840 |
| **0c. Slideshow on the slot store** | `DISPLAY_NEXT` / `DISPLAY_PREV` / `DISPLAY_SHUFFLE` effects, `od_slideshow.c`, sleep-surviving cursor; the trigger set of § 5.4: `WAKE` on the deep-sleeping targets (ESP32, BG22), `TIMER` with its per-target source, `BUTTON_DOUBLE` with the shared gesture classifier, and the per-class pending rules | BG22, XIAO nRF52840 for slides; ESP32 and nRF54 take the trigger and effect but have no store yet | Host tests for the trigger rules (timer phase lock and missed periods, wake divider, double-press window with and without a `DOUBLE` entry, one trigger per button wake, pending order and coalescing) and for every row of the image-action rules table (wrap both ways, empty set, single image, deleted cursor image, host display moves the cursor, live upload does not), shuffle (every image once per round, no repeat across the round boundary, add and delete mid-round, fallback beyond the mask, mask surviving sleep), period, skip-when-busy, pending-while-running. On glass: 3+ slots rotate unattended for 24 h; button next/previous; idle current unchanged between slides. Rotate on wake on BG22 through EM4 with the cursor intact. On ESP32: `WAKE` → LED on timer and button wakes, `BOOT` not fired by them. On nRF54: `TIMER` → LED |
| **1. Seam and core** | `od_hal_fs.h`, `od_media.c`, container, atomic commit, RAM-FS fake with power-cut injection and "medium gone" injection, fuzz target, shared-boundary checks extended | host only | Power cut at every write index never yields a displayable corrupt file or a stuck store; ASan/UBSan clean |
| **2. Wire family + file sink** | `od_cmd_media.c`, divert sink in `od_xfer`, `READ_IDENT` bit, corpus vectors in `tests/vectors/dispatch.json`, experimental opcodes in `od_dispatch_ops.h` until upstream assigns them | host + every ESP32 board, on the **internal partition** | Upload → list → display → delete on an ESP32-S3, plaintext and encrypted, raw and compressed, `0x0070` and PIPE. Rotate on wake (`WAKE → DISPLAY_NEXT` source 1) over at least 20 consecutive deep-sleep cycles, with divider and button wake; wake time and energy per slide measured. All 11 board configs build; "full" is refused cleanly on a 4 MB board |
| **3. nRF54LM20A filesystem backend** | Zephyr `fs_*` adapter, enable the board's `jedec,spi-nor` node, littlefs on the 8 MB part, deep power-down between uses | XIAO nRF54LM20A | Same matrix as phase 2; idle current with the part asleep |
| **3b. nRF54L15** | Whatever D7 decides: external NOR on config pins behind the same adapter, or nothing | XIAO nRF54L15 | Blocked on D7. If no storage is fitted the board keeps `TIMER` and has no store; that is recorded, not waived |
| **4. Host** *(external follow-up — `py-opendisplay`, not this repo)* | `media put/list/delete/show`, slideshow table builder | — | Tracked in `FOLLOWUPS.md` |
| **5. On-device decode** *(optional, gated on D5)* | § 9 | ESP32-S3 with PSRAM only | Separate plan |

Phases 0a–0c and phases 1–2 are independent and can run in parallel; within phase 0 the order
is fixed. **The companion SD plan can
start once phase 2 has passed on hardware.**

## 7. Files touched (expected)

- New: `shared/hal/od_hal_fs.h`; `shared/core/od_media.{c,h}`, `od_cmd_media.c`,
  `od_slideshow.{c,h}`; `targets/esp32-idf/hal/od_hal_fs_esp.c`;
  `targets/nordic-zephyr/src/od_hal_fs_zephyr.c` (phase 3) and an `od_action_app` adapter for
  Nordic (phase 0b); `tests/host/media_*_test.c`, an fs fake, a fuzz target; corpus vectors and
  handler tests for the existing `0x0047`–`0x004D` family (phase 0a).
- Changed: `shared/sources.cmake` (tier `APP_MEDIA`, never globbed), `od_caps.h`,
  `od_dispatch_ops.h`, `od_action.c` (+ each target's `od_action_app` adapter for the timer),
  `od_xfer.c` / `od_xfer_app.h` (third sink), ESP32 partition CSVs and board fragments,
  `targets/nordic-zephyr/zephyr/CMakeLists.txt` and the nRF54LM20A board files, BG22's
  `opendisplay_display.cpp` / `opendisplay_ble.c` (phase 0a fixes),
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
| Phase 0b touches all three Nordic boards for a feature only one can show slides with | The runner is small and already host-tested; its hardware rows are LED-level on the nRF54 boards |
| nRF54L15 ends up with no store | Stated as a blocked row (phase 3b) with a decision attached, not hidden |
| 4 MB ESP32 boards advertise a store too small to be useful | `CMD_MEDIA_INFO` reports real capacity; the host refuses up front; D8 decides whether to repartition |
| BG22 phase 0a fixes change shipped behaviour (etag, flash sleep) | Each is a defect against the documented contract; record in `DIVERGENCE_MATRIX.md` and re-run the BG22 slot rows |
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
| D0 | Which `opendisplay-protocol` branch is canonical? Upstream `main` lacks everything from 2.4 on | Settle before phase 0c — both new enum values depend on it |
| D1 | Stored format | A (panel-ready stream), compressed as received |
| D2 | Slideshow lives in the action table (`WAKE` / `TIMER` + `DISPLAY_NEXT`) or in a dedicated config packet? | Action table |
| D2a | On deep-sleeping targets, is rotate on wake the default and `TIMER` the exception? | Yes |
| D3 | XIAO nRF52840's 2 MB NOR: keep as raw slots, or convert to littlefs? | Keep slots in v1 |
| D4 | First filesystem backend: ESP32 internal partition? | Yes — it needs no new hardware |
| D5 | On-device JPEG/PNG? | No for now |
| D6 | Does a panel change wipe the file store (as it wipes the slot store)? | No — mark foreign files, never show them |
| D7 | nRF54L15 has nowhere to store frames. Fit an external NOR on config-named pins, repartition RRAM, or leave it without a store? | External NOR if the board is meant to run slideshows; otherwise leave it. Not RRAM |
| D8 | 4 MB ESP32 boards have 128 KB. Accept, or shrink the OTA slots to grow it? | Accept in v1; repartitioning shipped units is a migration of its own |
| D9 | BG22 through EM4: where do the rotate-on-wake cursor and the 4-byte shuffle mask live — EM4-retained backup storage or NVM3? | Retained storage if the part has it (no flash wear); NVM3 otherwise |
| D10 | Should ESP32 also get the slot store (needs an `od_hal_spi` implementation and an external NOR)? | No — the filesystem store covers ESP32 |
