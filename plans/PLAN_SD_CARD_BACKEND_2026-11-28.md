# SD card storage backend — spec and plan

**Status:** proposed, 2026-11-28. Design only; no implementation is in this document.

**Depends on:**
[PLAN_STORED_FRAMES_SLIDESHOW_2026-11-28.md](PLAN_STORED_FRAMES_SLIDESHOW_2026-11-28.md) ("the
frames plan"), phases 1–2: the `od_hal_fs` seam, the `.odf` container, the `MEDIA_*` commands
and the slideshow. This plan starts once phase 2 of that plan has passed on hardware.

**Goal:** an SD card is one more place stored frames can live — more capacity than any flash
part in the fleet, and removable, so a card can be filled on a PC.

**What this plan does not change:** the container format, the `MEDIA_*` command shapes, the
transfer plane, the slideshow. If SD work finds it needs to change one of those, that is a
defect in the frames plan's seam and is fixed there, not worked around here.

---

## 1. Why it is a separate plan

- The slideshow ships without it. SD adds capacity and sideload, not the feature.
- Its problems are hardware problems the frames plan does not have: a board with a socket, a
  power switch, card-to-card variation, a medium that can vanish, a filesystem a PC can corrupt.
- Nothing above `od_hal_fs` should move, so the two are independently reviewable and
  independently revertable.

## 2. Requirements

**Must**

- S1. Frames stored on the card are added, listed, removed and shown with the same `MEDIA_*`
  commands as on flash; a host sees only a different `backend` value in `CMD_MEDIA_INFO`.
- S2. FAT32, short (8.3) names only. No exFAT, no long file names.
- S3. The card is powered only while it is read or written, and draws nothing measurable in
  between.
- S4. No card, a card pulled at any moment, an unformatted card and a card with a damaged
  filesystem all leave the device running and reachable, and are reported, not guessed at.
- S5. Pins, bus and power switch come from device config, not from a board `#ifdef`.
- S6. A card filled on a PC with files in the `.odf` format displays without any BLE upload.
- S7. No cost on a target or board without a card: capability off means no code and no RAM.

**Should**

- S8. A host tool that prepares a card from ordinary image files.
- S9. A card moved between two devices with the same panel works in both.

**Out of scope**

- Encryption at rest. Anyone holding the card can read its images; documented, not solved.
- exFAT, USB mass storage, hot-plug detection by interrupt (a card-detect pin is optional and
  only an optimisation).
- SD on BG22 (no RAM for FAT) and on `telink-tlsr`.

## 3. Specification

### 3.1 Where it plugs in

```
od_media.c ──▶ od_hal_fs.h ──▶ targets/esp32-idf/hal/od_hal_fs_esp.c ──▶ ESP-IDF VFS
                                                              ├─ littlefs on the internal partition   (frames plan)
                                                              └─ FAT on sdspi / SDMMC                 (this plan)
```

One media store is mounted at a time. With a card configured and present the store is the card;
otherwise it is the flash backend if the board has one. `CMD_MEDIA_INFO` reports which. Using
both at once (and copying between them) is deliberately not specified.

### 3.2 Filesystem

- **FAT32 via FatFs**, LFN off (the store's file names are `NNNNN.odf`, already 8.3-safe),
  exFAT off (licensing and code size). One sector buffer shared across files; ≈ 4–5 KB of RAM,
  behind a per-target constant.
- Cards larger than 32 GB ship as exFAT and will not mount. They are reported as "unformatted /
  unsupported" and fixed with `CMD_MEDIA_FORMAT`, or by formatting FAT32 on a PC.
- **FAT is not power-loss safe.** The frames plan's rules carry the weight: write to `.tmp`,
  sync, rename, re-validate header and CRC before display. A cut during rename can leave a lost
  cluster chain; that costs space, never a wrong image. `CMD_MEDIA_FORMAT` is the recovery for a
  filesystem too damaged to mount; there is no on-device `fsck`.
- The store keeps everything under `/od/` and ignores every other file on the card.

### 3.3 `CMD_MEDIA_FORMAT` (`0x0096`, provisional)

`[0x00][0x96][confirm:4]` with a fixed confirm constant, so a stray frame cannot erase a card.
Replies "started" immediately; the result is read from `CMD_MEDIA_INFO` (formatting can take
many seconds). Refused while a transfer or a display is in progress. Applies to whichever
backend is mounted, so the flash backend gains it too.

Two additions to the frames plan's enums, both new values rather than new shapes:
`backend = SD_FAT` in `CMD_MEDIA_INFO`, and `OD_ERR_MEDIA_NO_CARD` / `_UNFORMATTED`.

### 3.4 Hardware binding — `FlashConfig` `0x2B` extension

The packet already names MOSI, SCK, CS and a power pin, has 20 reserved bytes, and marks
`flash_ic_type`, `bus_instance`, `mode` and the power fields "reserved for future".

| Field | Change |
|---|---|
| `flash_ic_type` | new values: SPI NOR with a filesystem, SD card, internal partition (0 keeps today's meaning) |
| `miso_pin` | carved from `reserved` — the packet has no MISO today |
| `power_pin`, `power_active`, `power_on_delay_ms`, `power_off_delay_ms` | become live |
| `mode` | SD: 0 = SPI, 1 = SDMMC 1-bit, 2 = SDMMC 4-bit |
| extra data pins, optional card-detect pin | carved from `reserved` for SDMMC |

All-zero new bytes mean exactly what the packet means today, so it is a MINOR change. It is a
canonical struct change and lands in `../opendisplay-protocol` first (external follow-up). The
XIAO nRF52840's flash pins, hard-coded in `targets/nordic-zephyr/src/od_cmd_flash.c`, should
move to the same packet when it exists.

### 3.5 Bus

- **v1: the card has its own SPI bus, or SDMMC.** On ESP32-S3 SDMMC pins are routable and
  4-bit mode is several times faster than SPI; SPI works on every ESP32 variant.
- **Sharing the panel's SPI bus is a follow-up, not v1.** It needs `od_hal_spi` to stop being
  single-device and the card to be initialised (with CS high) before the panel is addressed on
  the same wires. Record in `FOLLOWUPS.md`; do not bend the seam for it now.

### 3.6 Power

- Mount on demand, unmount when the operation ends. The card is never left powered across a
  sleep.
- **Power-off order:** unmount → stop the bus → set every card pin to high-impedance → cut the
  supply. A card whose data lines are still driven is back-fed and keeps drawing current.
- **Power-on:** supply on → `power_on_delay_ms` → init. Budget hundreds of ms; some cards are
  slow. That delay is added to every slide, which is acceptable against a 15–30 s refresh.
- A board with no power switch may still use a card, but it is flagged in `CMD_MEDIA_INFO` and
  is not a supported battery configuration: reported idle draw is 75–200+ µA and some cards
  never sleep, against the ~40 µA the nRF52840 idles at.

### 3.7 Card absent, pulled, or foreign

| Situation | Behaviour |
|---|---|
| No card at mount | Store reports "no card". If the board has a flash backend it is used instead; the slideshow runs on whatever is mounted, or does nothing |
| Card pulled while idle | Next operation fails, store goes unmounted, slideshow skips. Re-probed on the next slide or `CMD_MEDIA_INFO` |
| Card pulled mid-upload | Upload fails with a media error on END; the `.tmp` is swept at the next mount |
| Card pulled mid-display | The frame is read and validated **before** the panel is driven wherever RAM allows; where the frame is streamed, a read error aborts the refresh through the existing transfer-abort path and the panel's last image is not claimed as displayed |
| Card from another panel | Files show as "foreign" and are never displayed (frames plan § 5.2) |
| Card swapped for a different one | The store generation counter in `CMD_MEDIA_INFO` changes, so a host knows its cached listing is stale; the slideshow cursor resets |

### 3.8 Sideload

- **v1 format is `.odf` only.** A card is prepared by a host tool that renders a folder of
  images for a given device config and writes `/od/00001.odf …` to the mounted card (S8).
  Rendering uses the same host library as a live upload, so a sideloaded slide is identical to
  an uploaded one.
- **Order** is ascending id, as on flash. The tool numbers files in the order it was given.
- **Pre-dithered BMP (frames plan option E) is optional and later.** It lets a card be filled
  with no OpenDisplay tool at all, at the cost of a second reader, exact-colour matching rules
  and a device-side packer for every panel layout. Decide after v1 (D4).
- A sideloaded card bypasses the session gate, so every file is hostile input. The frames
  plan's bounds and fuzz target are the defence; this plan adds a FAT-level one: the store
  never follows anything but regular files of the expected name directly under `/od/`.

### 3.9 Security

- Images on the card are plaintext. On a device with encryption enabled this is a real
  downgrade from "frames only ever cross an authenticated link"; say so in the user docs and in
  `CMD_MEDIA_INFO` (a "removable, unencrypted" flag).
- Factory reset / unclaim deletes `/od/` on a mounted card. A card that is absent at reset keeps
  its files; that is unavoidable and documented.

## 4. Phases

Each phase ends with the full gate (`tools/check.sh --targets`) and its hardware rows in
`docs/HARDWARE_VERIFICATION_CHECKLIST.md`.

| Phase | Scope | Exit criteria |
|---|---|---|
| **S0. Hardware and protocol prerequisites** | Pick the board and bus (D1). `FlashConfig` extension and `0x0096` proposed upstream. Bench check: card + power switch on the chosen pins, sleep current with the card gated | A board on the bench that can power-cycle a card; upstream change filed |
| **S1. ESP32 backend on a dedicated bus** | `od_hal_fs_esp.c` gains FAT over sdspi (then SDMMC), mount on demand, power sequencing from config, backend selection, new error codes. Host fake gains "no card / pulled" scripts | Upload → list → display → delete on a card, plaintext and encrypted, raw and compressed, `0x0070` and PIPE. Slideshow across deep sleep. Sleep current unchanged from the no-card baseline. Three or more card brands |
| **S2. Robustness** | Every row of § 3.7 on hardware; `CMD_MEDIA_FORMAT`; exFAT and unformatted cards; damaged-FAT images in host tests | Each row observed and recorded; no hang, no watchdog reset, device stays reachable |
| **S3. Host tooling** *(external follow-up — `py-opendisplay`)* | "Prepare card" command; `media` commands report the backend | A PC-prepared card displays with no BLE upload |
| **S4. Nordic (nRF52840, nRF54)** | Zephyr disk access + FAT behind the same seam; the only route to a store on the nRF54L15, which has no flash to spare (frames plan D7) | Only when a Nordic board with a socket exists; skipped, not faked, otherwise |
| **S5. Optional** | Shared panel/SD bus; pre-dithered BMP reader | Separate decisions (D3, D4) |

## 5. Files touched (expected)

- Changed: `targets/esp32-idf/hal/od_hal_fs_esp.c`, board fragments and `sdkconfig` baselines
  (FatFs options), config parsing for the extended `0x2B`, `shared/core/od_cmd_media.c`
  (`FORMAT`, new error codes), `od_media.c` (backend selection only), `tools/check.sh`
  (boundary patterns for `ff.h`, `sdmmc*`, `esp_vfs_fat*`), host fs fake.
- Docs: `HARDWARE_MATRIX.md` (which boards carry a socket), `PRESET_PIN_MATRIX.md`,
  `HARDWARE_VERIFICATION_CHECKLIST.md`, `FOLLOWUPS.md`.
- Not touched: the container, `od_slideshow.c`, the transfer plane, `shared/protocol/*.h` by
  hand.

## 6. Risks

| Risk | Mitigation |
|---|---|
| No board in the fleet has an SD socket | S0 is a hard gate. The plan is blocked on hardware and says so, rather than being waived like NFC |
| Cards vary: init time, write stalls of hundreds of ms, sleep current | Qualify against several cards; always power-gate; writes stay in pump context with watchdog feeds and back-pressure |
| FAT corruption after a power cut | `.tmp` + rename + header/CRC re-validation; `FORMAT` as the recovery; state plainly that FAT is weaker than littlefs here |
| Back-feeding through data lines defeats the power switch | Tri-state before cutting power; the sleep-current row is an exit criterion, not a nice-to-have |
| Users insert exFAT cards | Clear "unsupported, format me" status rather than a silent failure |
| Pressure to share the panel bus to save pins | Out of v1 by decision; revisit with a design of its own |

## 7. Decisions needed

| # | Question | Recommendation |
|---|---|---|
| D1 | Which board gets the first socket, and on which interface (SPI or SDMMC)? | An ESP32-S3 board; SPI first because it works on every variant |
| D2 | Card and flash backends on one board: card wins when present, or host chooses? | Card wins; no copying between them in v1 |
| D3 | Shared panel/SD SPI bus | Not in v1 |
| D4 | Pre-dithered BMP sideload | Decide after v1, once the host "prepare card" tool exists |
| D5 | Is a card without a power switch a supported configuration? | Mains-powered boards only |
