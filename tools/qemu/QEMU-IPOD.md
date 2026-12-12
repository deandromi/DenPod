# DenPod on QEMU's iPod-Classic machine

`den_ipod_qemu.py` boots the real DenPod chain (bootloader → firmware) on the
`iPod-Classic` machine of the **qemu-ipod-classic** fork and captures the panel
with QEMU's monitor. It is a *model* of the S5L8702, not the device: what it
proves is `tested` in §14.5's sense, never `run`.

The fork lives at `../qemu-ipod-classic` in the owner's tree by default; any
other checkout is one `--qemu` away.

## 1. Build the emulator (macOS)

The fork's README documents a Linux/WSL build. On macOS with Homebrew:

```sh
brew install glib pixman ninja meson dtc          # if not already installed
cd ../qemu-ipod-classic
mkdir -p build && cd build
../configure --target-list=arm-softmmu \
    --disable-werror --disable-sdl --disable-gtk --disable-cocoa \
    --disable-coreaudio --disable-vmnet --disable-vnc --disable-slirp \
    --disable-capstone --disable-docs \
    --extra-cflags=-I/opt/homebrew/opt/openssl@3/include \
    '--extra-ldflags=-L/opt/homebrew/opt/openssl@3/lib -lcrypto'
ninja qemu-system-arm
```

Notes, each one earned on this Mac (macOS 27, arm64, QEMU 8.2 fork):

- `--disable-coreaudio` and `--disable-vmnet` are needed because the Objective-C
  compiler is only added to the build when Cocoa is enabled; their `.m`
  sources otherwise fail with "No host machine compiler".
- OpenSSL is keg-only under Homebrew, hence the explicit include and link paths.
  A build without `-lcrypto` links the SHA-1 device with undefined symbols.
- If configure stops with `found no usable distlib`, install it for the Python
  configure picked: `python3 -m pip install --user distlib`.
- `build/` is gitignored in the fork; the binary is
  `../qemu-ipod-classic/build/qemu-system-arm`.

## 2. Load mechanism

The fork's machine has no boot ROM, so it starts a guest the way its `-kernel`
hand-off intends:

| guest | how |
|---|---|
| bootloader ELF (default) | loaded at its own addresses (MOVE, `0x22020800`) and entered; the machine seeds the SVC stack and timer E first |
| `firmware.elf` (`--direct-firmware`) | diagnostic only: skips §10's chain and the boot-info page |

With the bootloader in place the chain is DenPod's own: it powers ATA, reads
the MBR, locates the `DENPBOOT` records, verifies the development-signed slot,
loads the image at `0x08000000` and jumps with the boot-info page. The firmware
then brings up the panel, wheel, storage, state partition, HFS+ library and
draws the Root screen.

## 3. The disk image

`den_ipod_qemu.py` builds it once into `build/tools/qemu-ipod/disk.img`
(`--rebuild-disk` rebuilds):

```text
MBR  entry 0  DENBOOT   128 MiB  records + firmware slot (tools/image/den_fw_pack.py --dev)
     entry 1  DENSTATE   64 MiB  den_state_log.h's DNB1 bank 0, empty log
     entry 2  music      HFS+     a volume holding an empty /denpod-index
```

- **MBR start and length are written in the unit `--mbr-units` names**:
  `block` (the default) is 4 KiB blocks, Apple's convention; `sector` is
  512-byte sectors, diskutil's convention (README Step 2). The layout is
  identical either way — only the encoding of the MBR words changes. Both
  the bootloader and the firmware accept either unit and choose by
  validation: the firmware (`den_storage_probe_mbr`) exposes windows only
  from the reading under which the state log opens or an HFS+ header
  answers, and from neither when both readings validate differently. A
  cached disk is reused as-is, so switching units wants `--rebuild-disk`
  or a fresh `--build-dir`.
- **Keys:** the boot records are signed with the development seed (`--dev`),
  which is public on purpose and never ships. No release key is read or needed;
  the bootloader in this tree carries the matching public half.
- **The music volume** is created with `hdiutil create -srcfolder … -layout
  NONE`, which produces a flat HFS+ filesystem (no partition table) holding a
  728-byte empty index: `den_index.h`'s header plus 27 zero anchors. The Root
  screen draws and every library screen is empty. `--music-hfs PATH` supplies a
  prepared volume instead (attach one with `hdiutil attach`, copy files,
  `hdiutil detach`); `--no-music` leaves the partition out and the firmware
  shows its E-07 error room.

## 4. Running

```sh
# from the DenPod root; the default script waits 8 s, dumps the Root frame, quits
python3 tools/qemu/den_ipod_qemu.py

# or through the fragment
make -f mk/tools.mk tools-qemu-ipod
```

The frame lands in `build/tools/qemu-ipod/root.ppm` (P6 PPM, 320×240). Convert
it for viewing with `sips -s format png root.ppm --out root.png`. The monitor log
is `build/tools/qemu-ipod/qemu.log`; `--trace unimp` (or `guest_errors`) writes
`build/tools/qemu-ipod/trace.log`.

The run is `-snapshot` by default: the guest never writes the disk image, so
every run starts from the same boot state. `--write` drops that and lets the
bootloader update the boot state (useful when reading the state back after a
refusal).

### Driving the wheel

Pass a monitor script with `--script`; commands are separated by `;`:

```sh
python3 tools/qemu/den_ipod_qemu.py --script "wait 8; dump a.ppm; \
  key e; key e; wait 2; dump b.ppm; key ret 800; wait 2; dump c.ppm; \
  key w 800; wait 2; dump d.ppm; quit"
```

| key | button |
|---|---|
| `q` / `e` | wheel anticlockwise / clockwise |
| `ret` | SELECT (centre) |
| `w` | MENU |
| `a` / `d` | previous / next |
| `s` | play / pause |

A key may carry a hold in milliseconds (`key ret 800`). The monitor's own
`sendkey` press is very short, and a press that is not held long enough can be
lost between the wheel's packet ticks, so the hold is the reliable form.

Script commands: `wait <seconds>`, `dump <path>`, `key <name> [hold-ms]`,
`monitor <command…>`, `quit`.

## 5. What was measured (2026-12-12, this tree)

- Root frame: `320×240`, 5 703 dark pixels, 55 colours,
  sha256 `179198203b906bf87992d0b88162f7ae31ec5e5929057dd1846e44db3cd86c2a`.
  The same frame, byte for byte, from the identical layout encoded in
  512-byte-sector MBR units (`--mbr-units sector`): before the firmware
  learned to choose by validation, that disk booted the bootloader and
  then gave the firmware no music partition (its E-07 room).
- Wheel: two clockwise steps change the selection frame
  (`18674e2887424bcd…`), SELECT opens a screen (`a752109673e7e0db…`) and MENU
  returns to the same frame. Frame hashes move with the UI, so they identify a
  build, not a promise.
- The bootloader's own state after a boot: slot 0 `GOOD`, generation 3,
  reason 0 in the `DENPBOOT` boot-state records (read back from a `--write`
  run).

## 6. Limits

- No boot ROM: the fork reproduces the hand-off state by hand, so a difference
  from the device's boot path is possible and would not show here.
- No USB, NAND, CE-ATA or RTC; the HFS volume is a fixture, not the companion's
  real library.
- The panel, PMU and ATA are models. Timing, the audio output and the real
  storage behaviour stay on §14.7's bench list.
- The emulator is a separate checkout; this repository neither builds nor
  vendors it.
