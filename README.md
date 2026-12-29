<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="logo-dark.png">
    <img src="logo.png" alt="DenPod" width="320">
  </picture>
</p>

*Your music, your iPod, your rules, without the hassle.*

A bootloader, firmware, and macOS companion app for the iPod Classic (6th generation), written from scratch. Native HFS+, no FAT32 workarounds, no cloud, a handy companion app and extra features that Apple and Rockbox forgot about. A music player doesn't need advertisements, recaps of your listening history or a tendency to promote you artists through algorithmic nonsense!

## Introduction

DenPod is an operating system for the iPod Classic 6th and 7th generation, paired with a sleek, minimal macOS companion app for macOS 26 and up. The latest published release is **DenPod 0.2**, built as a clean, reliable foundation for daily listening and ongoing development. Installation is guided and supervised inside `DenPod.app`, which bundles the DFU flasher and firmware images, with full terminal scripts available as a manual fallback.

### Another firmware/bootloader, why should I choose this one over the one I saw yesterday and the day before that on reddit?

DenPod is (so far) a very stable and lightweight firmware/bootloader for the iPod with a new fresh look compared to refurbished stock os alternatives or radically different firmwares that require more from the user than necessary, who just wants to listen to some music! DenPod also takes great inspiration from Roonserver's perspective on displaying and playing music, with the artists/bands and albums being front and center, the interface sleek and easy to navigate and of course attention to audio quality is present. DenPod in its current state is close to live up to the average user's expectations. Another goal of DenPod is making the iPod as power efficient as possible without losing any functionality whatsoever. Any feedback is much appreciated.

## Current facts and future goals

This header is for a list that continues to grow for facts about DenPod. In the list as seen below are future goals and the things already present that DenPod aims for:

- Complete stable Semi-automatic installation (finished and tested, including 24-hour resumable First Install)
- Easy installation (finished and tested, with guided setup in DenPod.app and Homebrew support)
- Extreme power-efficiency (mostly finished and tested (3-tier CPU scaling, WFI idle, dark/paused/static LCD flush skipping, cached turntable base, anti-brownout Charge Hold below 3.670 V with 3.790 V recovery and bootloader pre-charge); full real-world battery measurements in progress)
- Consistent UI everywhere (finished and tested (unified DenPod museum design across the iPod and the macOS companion app, Beside cover and Sleeve layouts, Studio/Playhead/Waveform progress bars, animated turntable beside lyrics))
- Wide range of supported audio codecs (finished and tested (currently supported: FLAC, ALAC, WAV, AIFF, MP3 & AAC-LC, including 32/44.1/48 kHz and gapless playback))
- Complete anti-corruption prevention against loss of **Music** files (finished and tested)
- Bit-perfect audio (technically finished, ReplayGain, 10-band EQ, 6-level safe volume limit, clickless pause/resume/skip ramps and integer playback speed `0.85×–1.5×` included; bit-exact hardware output measurement still pending)
- Built to sustain a giant library of music (finished and tested (page-cached v1.1 index directories and hash lookups, single-pass letter ladder, chunked index text decoding, fast v1.1 index writer and cached disk playlist windows; 200,000-track fixture opens in ~0.15 ms on host))
- Safer updates and repairs (finished and tested (dual-slot A/B firmware updates, signing-key verification before flashing, confirmed-slot protection, verified file repair and ASan/UBSan-fuzzed C99 parsers))
- No user facing annoyances (finished, always kept measure with during development)
- True shuffling (finished and tested (smart shuffle following logical queue order))
- Quick repair options (finished and tested)
- Fun games designed for the wheel (finished and tested (current games: 2048, Sudoku, Needle Drop, Chess, Music Timeline, Solitaire, Minesweeper, Othello, Snake, Connect Four, Tetris & Album Cover Memory, all with saved progress and round history/replays))
- More media kinds (finished (current media kinds include: Music, Podcasts, Audiobooks & games))
- Podcast/audiobooks feed watching (finished and tested (companion podcast persistence, refresh-all, OPML import/export and on-demand bulk episode downloads))
- Offline Sonic DNA & Mood Compass (finished and tested (8-band acoustic fingerprint, pause/resume batch Sonic DNA & loudness analyzer with CPU budgets, Find Similar on the iPod and Mac, and an 8-direction integer-only Mood Compass))
- Seekable timed lyrics & full-text lyric search (finished and tested (scroll timed lyrics beside the turntable on the iPod to jump to any line, search lyric phrases anywhere in the Mac app))
- Focused listening modes on the iPod (finished and tested (Blind Listening, Album Premiere, One Perfect Hour, three persistent Listening Rooms, Quick Memory Pins via Play-hold, On-the-Go playlist sync & Personal Liner Notes))
- Companion Discover & Studio workspace (finished and tested (Musical Journey, live loudness-matched A/B Mastering Vault, Intelligent Transitions with live join preview, Mixtape Studio & Time Capsule with portable Archive & PDF Booklet export, read-only Library Archaeology with 1-click safe metadata repair, Musical X-Ray credits, Digital Box Sets & live offline DenPod Radio))
- Calm daily library & sync tools on macOS (finished and tested (Find Everywhere with ⌘F, lossless in-place Tag & Cover Editor, optional Manual/Automatic Watch Folder inbox, built-in live iPod Simulator, one-click Sync Preview, visible sync & lyric warnings, and an actionable flat Storage & Device Health ledger))

## Installation

**0.2** includes the release bootloader in `DenPod.app` (build 6) and as a separate download. If you built DenPod locally, check which key signed your firmware before changing anything. A release bootloader refuses development firmware even when the version numbers match. If your iPod is already restarting, keep your backup and avoid First Install.

Open **DenPod.app** to start First Install. Choose **Set up my iPod** or **Explore first**. You can reopen setup from **Updates & Repair**. First Install erases the selected disk. Check the disk and choose a verified backup before continuing.

Keep the iPod connected while DenPod prepares and ejects it. Follow the prompts on your Mac to enter DFU mode. If preparation stops, check the failed step and use **Try Again** in the same session. If the app closes after partitioning, reconnect the same iPod in Disk Mode and open First Install in the same build. Choose **Resume installation** within 24 hours. This requires a USB serial and a completed saved step. **Start over** discards that step. The revised flow still needs a hardware run. The manual steps below are available for experienced users.

---

Make sure you have an iPod Classic 6th or 7th generation iPod. You are responsible for the installation process, any errors that do get caused by the code from DenPod is much appreciated shared on the issues page. The installation goes as follows:

### Step 1: Preparation (Builds, Apple Device Manager Loop & DFU Detector)

**What you need:** macOS, a genuine USB 30-pin cable, `mks5lboot` at `/path/to/mks5lboot`, and an iPod Classic 6th/6.5th/7th Gen (`ip6g`). The DenPod Companion app includes a guided First Install flow, and these terminal steps remain the manual fallback if it cannot complete.

**Get the DenPod binaries.** Pick whichever option is easier for you.

**Option A — Download a release (easiest)**

Get `DenPod-macOS.dmg` from GitHub Releases and copy `DenPod.app` to `/Applications`. For manual installation, also download `DenPod-bootloader-ipod6g.ipod` and `DenPod-firmware-ipod6g-dev.part` from the same release. The `.denpod` package is for firmware updates. If macOS Gatekeeper blocks the ad-hoc signed app once it is installed in `/Applications`, run this once:

```sh
xattr -dr com.apple.quarantine /Applications/DenPod.app
```

**Option B — Build locally from `/path/to/DenPod`:**

```sh
cd /path/to/DenPod
make -f mk/tools.mk tools-release-local
make -f mk/companion.mk companion-app COMPANION_CONFIG=release
```

Building the bootloader and firmware from source needs the pinned `arm-elf-eabi-gcc 9.5.0` toolchain. The first command produces `/path/to/DenPod/build/release/bootloader-ipod6g.ipod` and `/path/to/DenPod/build/release/firmware-ipod6g-dev.part`; the second produces `/path/to/DenPod/build/companion/DenPod.app`.

**Open Terminal 1 — Apple Device Manager pause loop:** macOS helper processes (`AMPDevicesAgent`, `AMPDeviceDiscoveryAgent`, `com.apple.amp.devicesui`, `iTunesHelper`) can grab the iPod and interrupt the USB handshakes needed for Disk Mode and DFU. Pause them for the duration of the install:

```sh
python3 /path/to/DenPod/tools/install/den_apple_monitor.py
```

Keep Terminal 1 running until Step 4 finishes!

**Open Terminal 2 — DFU detector loop:** Start this now, in a second terminal window, so it is already listening when you enter DFU mode later:

```sh
/path/to/mks5lboot --dfuscan --loop 1
```

Keep Terminal 2 open in the background until Step 4.

### Step 2: Partition the iPod (Apple Disk Mode + Script)

**Put the iPod into Apple Disk Mode:** Hold **Menu + Select (Center)** until the screen reboots (~8–12 seconds), and as soon as the Apple logo appears, release **Menu** and hold **Select + Play/Pause** until "Disk Mode / OK to disconnect" appears. Plug in USB.

**Identify your iPod's disk safely:**

```sh
diskutil list external physical
```

Look for your iPod size and note its whole-disk identifier (`/dev/diskN`, e.g. `/dev/disk4`). **Never use `/dev/disk0` or your internal Mac SSD.**

**Run the partitioning script** in Terminal 3, so Terminals 1 and 2 stay running:

**Option A — Wipe with backup (Recommended):**

```sh
bash /path/to/DenPod/tools/install/den_partition_ipod.sh --disk /dev/diskN --backup /path/to/ipod-backup
```

Add `--raw-backup /path/to/ipod-raw.img` if you also want a full raw disk image backup, and `--name DenPod` if you want a custom volume name instead of `DenPod`.

**Option B — Wipe without backup:**

```sh
bash /path/to/DenPod/tools/install/den_partition_ipod.sh --disk /dev/diskN --no-backup
```

You do not need to calculate any sectors yourself. The script handles the layout automatically: it creates the 135 MB boot reserve + 68 MB state reserve + Journaled HFS+ volume (`DenPod`), writes the `0xDF` MBR state partition + `DNB1` banks, and creates the initial `/denpod-index` and `.denpod/device.json`.

### Step 3: Install the Firmware (Apple Disk Mode)

Keep the iPod connected in Apple Disk Mode and run:

```sh
bash /path/to/DenPod/tools/install/den_install_firmware.sh --disk /dev/diskN --part /path/to/DenPod-firmware-ipod6g-dev.part
```

If you built locally, `--part /path/to/DenPod/build/release/firmware-ipod6g-dev.part` can be omitted or specified explicitly. The script auto-detects whether the `.part` file starts at sector `0` or sector `0x4000` (`partition` vs `records`), writes the firmware payload safely at LBA `16384` without overwriting MBR sector `0` or HFS+, verifies the `DENPBOOT` header back from disk, and ejects the iPod cleanly.

### Step 4: Install the Bootloader (DFU Mode)

Keep Terminal 1 (`den_apple_monitor.py`) and Terminal 2 (`mks5lboot --dfuscan --loop 1`) running.

Put the iPod into **DFU mode**: hold **Menu + Select (Center)** for ~12 seconds until the screen goes black and **keep holding for 2–3 extra seconds** after it shuts down so it stays in DFU instead of rebooting into Apple Mode.

Watch Terminal 2 until it prints a detected DFU device, then press **Ctrl-C** in Terminal 2 and immediately flash the bootloader (**never pass `--single`** — `--bl-inst` permanently installs the bootloader):

```sh
/path/to/mks5lboot --bl-inst /path/to/DenPod-bootloader-ipod6g.ipod
```

For a local build, pass `/path/to/DenPod/build/release/bootloader-ipod6g.ipod` to `--bl-inst`.

Wait for the iPod to reboot into DenPod. Once DenPod has booted, go back to Terminal 1 and press **Ctrl-C** to stop `den_apple_monitor.py` so macOS resumes normal USB handling.

### Step 5: Launch DenPod Companion & Connect via USB

Copy `DenPod.app` into `/Applications/DenPod.app` (if downloaded, run `xattr -dr com.apple.quarantine /Applications/DenPod.app` once). Open it and plug the iPod in over USB while it is running DenPod:

```sh
open /Applications/DenPod.app
```

DenPod mounts as Journaled HFS+ and maintains `/denpod-index` on the device, so **always transfer and sync music through the DenPod Companion app** rather than manually dragging tracks in Finder. The companion's guided First Install covers Steps 2–4; the manual path above remains the fallback when the automatic flow cannot finish.

