# Image store and slot work — state of the code, 2026-11-28

**Status:** findings, not a plan of work. Input to
[PLAN_STORED_FRAMES_SLIDESHOW_2026-11-28.md](PLAN_STORED_FRAMES_SLIDESHOW_2026-11-28.md) and
[PLAN_SD_CARD_BACKEND_2026-11-28.md](PLAN_SD_CARD_BACKEND_2026-11-28.md).

**How it was produced:** a read-only survey of code and docs at `dd8f583`. Nothing was built,
run or flashed. References are `path:line` at that commit and will drift. **[V]** = read in
code; **[I]** = inferred. The findings were not independently re-checked after the survey, so
confirm a reference before acting on it.

Paths are shortened where unambiguous: `od_imgstore.c` and `od_flash_nor.c` are in
`shared/core/`; "BG22" is `targets/efr32bg22-slc/`; "Nordic" is `targets/nordic-zephyr/src/`;
"checklist" is `docs/HARDWARE_VERIFICATION_CHECKLIST.md`.

---

## 1. On-flash layout

| Item | Fact | Reference |
|---|---|---|
| Superblock | 32 bytes at address 0; owns the first 4 KiB sector. `[0..3]` magic `0x53494449`, `[4]` version 1, `[5]` slot_count, `[8..11]` slot_stride, `[12..15]` geometry_hash | `od_imgstore.c:10-12, 83-96` |
| Version | Written, never checked on mount | `od_imgstore.c:134-137` |
| Remount | Missing magic, or any difference in hash, stride or count, reformats: superblock sector erased and rewritten, first sector of each slot erased. Slots are never adopted | `od_imgstore.c:138-153` |
| Slot header, default (32 B) | `[0..3]` `0x4C53444F` "ODSL", `[4]` state, `[5]` colour_scheme, `[6]` pass_count, `[8..9]` width, `[10..11]` height, `[12..15]` payload_len, `[16..19]` CRC-32 | `od_imgstore.c:247-257` |
| Slot header, write-once (`OD_IMGSTORE_WRITE_ONCE_HEADER=1`, Nordic only) | A whole 256 B page, one program at finish, CRC-32 of bytes `[0,20)` at offset 20. Exists because the Puya P25Q16H corrupts bytes programmed twice. An unfinished slot has no magic, reads FREE; WRITING never appears | `od_imgstore.c:15-29, 320-332` |
| State lattice | FREE 0xFF → WRITING 0xFE → VALID 0xFC → BAD 0x00 | `od_imgstore.h:40-45` |
| BAD | Never written. Reported on read when VALID has payload_len 0, a length larger than the slot, or (write-once) a header CRC mismatch | `od_imgstore.c:194-201` |
| Digest | zlib-compatible CRC-32 over the stored (inflated) bytes, accumulated while streaming | `od_config_store.c:30-44`, `od_imgstore.c:292` |
| Geometry hash | `(w<<16) ^ (h<<4) ^ scheme` on both targets. **pass_count is not in it**, although the header comment says it is **[V]** | Nordic `od_cmd_flash.c:78-80`, BG22 `opendisplay_ble.c:386-388`, `od_imgstore.h:66` |
| Stride | `ceil((HDR + slot_payload_max) / 4096) × 4096`; payload max is the panel's `od_color_display_geometry().total_bytes` | `od_imgstore.c:114-116` |
| Slot count | `min(32, (part_size − 4096) / stride)` | `od_imgstore.c:119-129` |
| Capacity | Whole part size from JEDEC capacity codes 0x10–0x18; above 16 MiB refused (3-byte addressing) | `od_flash_nor.c:110-116` |
| Driver | Commands 03/02/20/05/06/9F/B9/AB, 4 KiB sectors, 256 B pages, no SFDP; page-crossing programs refused | `od_flash_nor.c:178` |

## 2. Write path

1. **PRELOAD (`0x004A`)** sets `s_armed` / `s_armed_slot` after checking mounted and
   `idx < slot_count`. Flash untouched. — BG22 `od_cmd_flash.c:134-154`; Nordic
   `od_cmd_flash.c:222-236`.
2. **START.** The arm is consumed in the target's `od_xfer_app_begin_full()` before the panel is
   powered. — BG22 `opendisplay_display.cpp:1110-1120`; Nordic `opendisplay_display.c:625-636`.
   - `od_imgstore_begin()` erases the whole slot synchronously inside the START handler, then
     (default layout) programs a WRITING header. — `od_imgstore.c:235`.
   - Both targets pass pass_count = 1.
3. **Which uploads are diverted.** `begin_full` is reached from `0x0070`
   (`od_xfer_direct.c:79`) and from a PIPE full upload (`od_xfer.c:865`).
   - BG22 has `OD_CAP_PIPE=0` (`shared/profiles.cmake:24`): only `0x0070` there.
   - **Nordic diverts PIPE full uploads too [V]** — the checklist's XIAO row used compressed
     PIPE (checklist `:1375`). The protocol header says "applies ONLY to 0x0070"
     (`shared/protocol/opendisplay_protocol.h:665`).
   - `0x0085` and partial uploads never reach `begin_full`.
4. **DATA.** Inflation is in the shared transfer plane; the sink passes inflated bytes to
   `od_imgstore_write()`. Sequential only, page-split, no buffer. — BG22
   `opendisplay_display.cpp:776-781`; Nordic `opendisplay_display.c:668-670`.
5. **END.** `od_xfer_app_refresh()` calls `od_imgstore_finish()`. — BG22
   `opendisplay_display.cpp:1188-1194`; Nordic `opendisplay_display.c:706-712`.
   - Default layout: digest programmed first, then state → VALID in a separate program
     (`od_imgstore.c:334-342`). A short payload aborts and returns false.
   - Completion frame is `0x73` if committed VALID, else `0x74` (`od_xfer_direct.c:244-300`).
6. **Abort / disconnect.** `od_imgstore_abort()` drops RAM state only; the slot stays WRITING
   (reads FREE in the write-once layout). The arm is cleared on any transfer abort. — BG22
   `opendisplay_display.cpp:756-759`; Nordic `od_cmd_flash.c:248-256`. BG22 also routes the
   transport fail-safe here (`opendisplay_display.cpp:746-748`). Nordic's
   disconnect-with-no-transfer path was not traced **[I]**.
7. **Nordic-only guard.** `s_storing` makes LIST and ERASE NACK while a preload is open, so they
   cannot power the part down mid-write. — Nordic `od_cmd_flash.c:109-123, 180, 209`; commit
   `5c8f808`.

## 3. Display path

- **`od_display_from_slot_arm(idx)`** serves both `0x004B` and `od_action_app_display_slot()`.
  It requires: a display configured; no transfer in progress; (Nordic) no migration needed; slot
  VALID; width/height/scheme equal to config. It sets a single `s_pending_slot`; a later request
  replaces it. ACK precedes the refresh; no completion or failure is reported. — BG22
  `opendisplay_display.cpp:1240-1261`; Nordic `opendisplay_display.c:745-764`.
- **Service** runs in the main loop's `opendisplay_display_service()`: re-validates, requires
  `payload_len == geometry.total_bytes`, reads in `OPENDISPLAY_DECOMPRESSION_CHUNK_SIZE` steps
  into the decompression scratch. Each `od_imgstore_read()` re-reads the slot header
  (`od_imgstore.c:361-372`). — BG22 `opendisplay_display.cpp:1265-1333`; Nordic
  `opendisplay_display.c:766-829`.
- **To the panel:** BG22 feeds `xfer_app_write_full`, the same function uploads use, including
  the plane split. Nordic feeds `od_xfer_app_begin_full` / `od_xfer_app_write` /
  `od_xfer_app_refresh(REFRESH_FULL)`. The refresh blocks the loop on both.
- **Multi-pass:** none. pass_count is stored and never read; `0x0085` drive-mode frames cannot be
  stored.
- **Etag:** both forget the displayed etag when drawing from a slot.
- **Queue cancellation:** Nordic cancels a queued slot when an upload starts
  (`opendisplay_display.c:572-574`). BG22 does not (§ 8, defect 2).

## 4. Per-target status

| Target | Store | `0x0047`–`0x004B` | `0x004C`/`0x004D` | Flash pins | Deep power-down |
|---|---|---|---|---|---|
| BG22 | `OD_CAP_IMGSTORE=1` (`shared/profiles.cmake:35`), `APP_IMGSTORE` linked (`opendisplay-bg22.cmake:318`) | answered | shared `od_cmd_action.c` | Config `0x2B`; MISO read from `reserved[0]` (`opendisplay_ble.c:380-385`). The shipped preset has MISO 0xFF, so the store stays unmounted (checklist `:169-172`) | `0xB9` at boot (`opendisplay_ble.c:1627`); mount wakes with `0xAB` and the part is **never powered down again**, including before EM4 (`:2284-2288`). Mounted only at boot, not after a config write (`:2029`; checklist `:137`) |
| Nordic `xiao_nrf52840` only | `=1` plus write-once header (`zephyr/CMakeLists.txt:196-199, 379-384`) | answered | routed (`OD_CAP_ACTION` defaults to `OD_CAP_IMGSTORE`, `od_caps.h:46-48`) but **both NACK** — no `od_action` linked (`od_cmd_flash.c:255-265`) | **Hard-coded** P0.20/24/21/25 (`od_cmd_flash.c:27-28`), bit-banged | Woken and slept around every operation (`od_cmd_flash.c:34-56`); remounted on config reload (`opendisplay_ble.c:1045, 1123`) |
| Nordic nRF54 boards | no | unrouted (silent) | unrouted | — | — |
| ESP32 | no | unrouted | answered; `DISPLAY_SLOT` entries inactive, stub is a no-op (`od_action_app_esp.cpp:28-31`) | — | — |
| telink | no (`CMakeLists.txt:76-77`) | unrouted | unrouted | — | — |

## 5. Action table as it relates to stored images

- **Triggers:** BOOT, BUTTON_PRESS, BUTTON_LONG (never emitted, always inactive), NFC_FIELD,
  HOST, TEMP_ENTER, TEMP_EXIT. — `od_action.h:50-65`.
- **Effects:** NONE, LED, LED_STOP, DISPLAY_SLOT (fixed slot in arg0), BUZZER. —
  `od_action.h:67-73`.
- **No timer or periodic trigger, and no next-slot effect [V].**
- **Limits:** at most 8 steps × 2.55 s, no loops (`od_action.h:84-89`); only the first matching
  enabled entry runs; a trigger arriving while a sequence runs is dropped
  (`od_action.c:315-320`).
- **Servicing:**
  - BG22 calls `od_action_service` every superloop pass and ignores the return value
    (`app.c:61`), so delays advance only when something else wakes the loop **[I]**.
  - ESP32 calls it in `loop()` and in idle delays, not in claim mode (`main.cpp:979, 1142`).
  - Nordic does not run it.
- **Deep sleep:** runner state is RAM only. BG22's EM4 wake is a reset and BOOT fires on every
  boot, EM4 wakes included (`opendisplay_ble.c:2031-2035`). ESP32 skips BOOT on a deep-sleep
  wake (`main.cpp:343`).

## 6. Test coverage

| Test | Covers | Gap |
|---|---|---|
| `tests/host/imgstore_nor_test.c`, both header layouts (`drive_coverage.cmake:66-80`) | Wake before JEDEC read, floating-bus ids, 4-byte parts refused, page-cross / erase / read bounds, stride and count, remount keeps slots, geometry or stride change reformats, short payload not VALID, erase one and all, torn VALID reads BAD, no double-programmed byte in write-once mode, power cut at every byte of every operation | Simulator never reports busy (`:85`), so timeout paths are untested |
| `silabs_slot_draw_test.c` | Real BG22 slot draw: two-plane split, single plane, idle afterwards | — |
| `xfer_test.c:937` | A stored END keeps the displayed etag | Uses a fake target, so it misses the BG22 defect in § 8 |
| `action_test.c` (~30 cases, with and without the store, `drive_coverage.cmake:52-64`) | Runner behaviour | — |
| `fuzz_config_drive.c` | `od_action_reload`, `od_action_service` | No fuzzer for the store |

Untested: both targets' `od_cmd_flash.c` handlers; the PRELOAD → divert → END flow end to end;
the Nordic slot display. `imgstore_app_test_stub.c` returns `OD_CMD_UNKNOWN`;
`dispatch_test.c:215-221` checks routing only. `tests/vectors/dispatch.json` has no vectors for
`0x0047`–`0x004D`.

## 7. Hardware verification (as recorded in the checklist)

| Board / date | Verified | Open |
|---|---|---|
| BG22 OD58FFC4, 2026-11-06 (`:1492-1522`) | Probe (Puya, 512 KiB, 25 slots); preload without display (2.3 s); slot display on camera; ACTION_FIRE → DISPLAY_SLOT on camera | BUTTON_PRESS and NFC triggers. The temperature-chatter row is still marked FAILED although the code now has hysteresis and per-entry bits (`od_action.c:84-113`) — needs a re-run |
| BG22 OD13FA1E, 2026-11-11 (`:169-173`) | 31 × 16 KiB slots; preload → VALID, display, erase, refuse | Glass not checked |
| BG22, six units, 2026-11-13 (`:137-138`) | Preload and display of slot 0 on all six | Mounts only after a reboot |
| Nordic XIAO EN04 (`:1375-1378`) | Two 16128 B PIPE preloads; persistence across reboot; empty slot refused; display by eye; single-slot erase; 141.5 µA idle | ERASE 0xFF, preload interrupted mid-transfer, encrypted use, the 178 µA reading after a session (`:1393`) |
| ESP32, nRF54 | not applicable | — |

## 8. Defects, stale notes and sharp edges

**Defects [V]**

1. **BG22 displayed-etag is set by a stored upload.** `begin_full` calls
   `displayed_etag_forget()` even when diverting (`opendisplay_display.cpp:1093`), and the
   refresh never calls `od_xfer_note_refresh_stored()` as Nordic does
   (`opendisplay_display.c:710`). A stored `0x0070` END carrying an etag therefore sets the
   *displayed* etag to the stored frame's (`od_xfer_direct.c:283-289`).
2. **BG22 never clears a pending slot display** on upload start or abort; Nordic does
   (`opendisplay_display.c:572-574`).
3. **BG22 leaves the flash awake after mount**, including before EM4
   (`opendisplay_ble.c:2284-2288`).
4. **Blocking I/O in command handlers.** Every erase and program uses the `_sync` spin wrappers
   the driver labels boot-time only (`od_flash_nor.h:63`). Worst case is ERASE_ALL: slots ×
   stride/4096 sector erases, each with a 400 ms timeout and no watchdog feed **[I]**.

**Spec and code disagree**

| Spec says | Code does | Reference |
|---|---|---|
| ACK/NACK are inverted on BG22 (`@conformance`, `opendisplay_protocol.h:562-566`) | Stale: both handlers use `RESP_ACK`/`RESP_NACK` = 0x00/0xFF | `opendisplay_protocol.h:1239-1240`; cf. `docs/SESSION_2026-11-06.md:166` |
| Largest frame is `slot_stride − 32` | Wrong on Nordic, where the header is 256 B | § 1 |
| `FLASH_INFO` fields are meaningless when unmounted | Nordic reports stride and capacity even when unmounted | Nordic `od_cmd_flash.c:166-169` |
| PRELOAD applies only to `0x0070` | Nordic diverts PIPE too | § 2 |
| BUTTON_PRESS matches by equality (`opendisplay_structs.h:1579`) | Matches by mask | `od_action.c:264-265` |
| Slot arguments validated at load (`od_action.h:108-110`) | Nothing checks them | — |
| `od_flash_nor_poll_ready()` exists (`od_flash_nor.h`) | It does not | — |
| "Only efr32bg22-slc turns it on" (`od_caps.h:36`, `shared/sources.cmake:319`) | Nordic's XIAO board does too | § 4 |

The canonical `../opendisplay-protocol` `main` is still at protocol 2.2; the vendored headers
are ahead of it (frames plan, decision D0).

**Sharp edges (by design, but they bound what can be built on top)**

- The arm is one-shot, cleared on any abort; the last PRELOAD wins.
- The slot is erased at START, so a failed upload loses the old image.
- A geometry change wipes the store.
- Hard cap of 32 slots, all the same size: one full uncompressed frame.
- One pending display, with silent failure.

## 9. What a filesystem-backed store could reuse, and what it must replace

**Reusable as is**

- `od_hal_spi` (transaction-level, explicit CS) and both bit-banged implementations.
- `od_flash_nor` (identify with wake, bounded read, page-safe program, sector erase), apart
  from the blocking `_sync` use.
- Streaming CRC (`od_config_store_crc32_update`).
- The transfer-sink divert pattern: arm checked in `begin_full`, `write` redirected, `refresh`
  → finish, `od_xfer_note_refresh_stored`.
- The slot-draw loop (read chunk → `xfer_app_write_full`), which already handles planes on
  BG22.
- The action runner, the `DISPLAY_SLOT` → `od_display_from_slot_arm` queue, `ACTION_INFO` and
  `ACTION_FIRE`.

**Must be replaced or extended**

- The fixed stride, 32-slot superblock and reformat-on-geometry policy.
- Index-only addressing and the 6-byte LIST record.
- Storing inflated frames only.
- The single pending-display slot.
- Target coverage: ESP32 has no store; Nordic has hard-coded pins and no action runner.
- New action trigger and effect values (timer, next), plus a wake source that survives BG22 EM4
  and ESP32 deep sleep, which today lose all runner state.

## 10. Consequences for the two plans (applied to the frames plan in the following commit)

1. **Frames plan § 1 overstates the store's reach**: it says "BG22 + Nordic"; only the XIAO
   nRF52840 has it, not the nRF54 boards.
2. **Frames plan phase 0 is larger on the XIAO than stated**: the action runner is not linked
   there, so `APP_ACTION` and an `od_action_app` adapter come first.
3. **Frames plan § 5.3 says the divert is "exactly like `CMD_FLASH_PRELOAD`"** and lists PIPE as
   new for the file sink; PIPE is already diverted on Nordic, and the spec, not the code, is
   what is out of date.
4. **Defects 1–3 in § 8 sit on the path phase 0 exercises** (BG22 slideshow on the slot store)
   and should be fixed or consciously accepted before it.
5. **The timer design must account for BG22**: `od_action_service` delays only advance when
   something else wakes the superloop, and an EM4 wake is a reset that re-fires BOOT.
6. **Wire-corpus and handler tests for `0x0047`–`0x004D` do not exist**; adding the `MEDIA_*`
   family on the same pattern without them repeats the gap.
