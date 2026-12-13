<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="logo-dark.png">
    <img src="logo.png" alt="DenPod" width="320">
  </picture>
</p>

*Your music, your iPod, your rules, without the hassle.*

A bootloader, firmware, and macOS companion app for the iPod Classic (6th generation), written from scratch. Native HFS+, no FAT32 workarounds, no cloud, a handy companion app and extra features that Apple forgot about. A music player doesn't need advertisements, recaps of your listening history or a tendency to promote you artists through algorithmic nonsense!

## Status

DenPod is currently very much in development and I expect to be able to release a V1 for it within a week or 2. It has been tested on multiple iPods as of yet, none of which needed reformatting to an unstable disk format (fat32) and instead kept the safety of the journaling HFS+. The companion app isn't close to finished yet and still lacks most of its practical functionality and use combined with DenPod configured iPods. DenPod currently doesn't include a non-preview releases, a new preview release is however built daily on the latest code from main.

### Another firmware/bootloader, why should I choose this one over the one I saw yesterday and the day before that on reddit?

DenPod is (so far) a very stable and lightweight firmware/bootloader for the iPod with a new fresh look compared to refurbished stock os alternatives or radically different firmwares that require more from the user than necessary, who just wants to listen to some music! DenPod also takes great inspiration from Roonserver's perspective on displaying and playing music, with the artist and albums being front and center, the interface sleek and easy to navigate and of course attention to audio quality. DenPod in its current state doesn't live up to the average user their expectations. DenPod is however rapidly improving with the basic functionalities and interfaces for a music player already finished.

## Installation

DenPod currently expects a user to be well experienced with the terminal due to the installation process. The future goal is to have users be able to install the companion app, hook the iPod up in Apple Disk Mode, format the iPod and finally flash the DFU all in the DenPod companion application. Also important to note is that DenPod is currently strictly (Journaled)HFS+ only, FAT32 support won't be added in the future. This choice is to assure stability and actively avoid data corruption and weird glitches that iPods tend to experience when formatted in FAT32. The companion application is also not available for Windows yet, but it may in the future. 

---

Make sure you have an iPod Classic 6th or 7th generation iPod. Also keep in mind that non-modded HDD iPods have not yet been tested with Denpod, you are responsible for the installation process, any errors that do get caused by the code from DenPod is much appreciated shared on the issues page. The installation goes as follows:

### Step 1: Preparation (Builds, Apple Device Manager Loop & DFU Detector)

**What you need:** macOS, a genuine USB 30-pin cable, `mks5lboot` at `/path/to/mks5lboot`, and an iPod Classic 6th/6.5th/7th Gen (`ip6g`). The DenPod Companion app is intended to automate all of these terminal steps in the future, so today they are done by hand once, in order.

**Get the DenPod binaries.** Pick whichever option is easier for you.

**Option A — Download a release (easiest):** Download `DenPod.app` (or `.dmg`), `bootloader-ipod6g.ipod`, and `firmware-ipod6g-dev.part` from the GitHub Releases page and place them under `/path/to/...`, for example as `/path/to/DenPod.app`, `/path/to/bootloader-ipod6g.ipod`, and `/path/to/firmware-ipod6g-dev.part`. If macOS Gatekeeper blocks the ad-hoc signed app once it is installed in `/Applications`, run this once:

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
bash /path/to/DenPod/tools/install/den_install_firmware.sh --disk /dev/diskN --part /path/to/firmware-ipod6g-dev.part
```

If you built locally, `--part /path/to/DenPod/build/release/firmware-ipod6g-dev.part` can be omitted or specified explicitly. The script auto-detects whether the `.part` file starts at sector `0` or sector `0x4000` (`partition` vs `records`), writes the firmware payload safely at LBA `16384` without overwriting MBR sector `0` or HFS+, verifies the `DENPBOOT` header back from disk, and ejects the iPod cleanly.

### Step 4: Install the Bootloader (DFU Mode)

Keep Terminal 1 (`den_apple_monitor.py`) and Terminal 2 (`mks5lboot --dfuscan --loop 1`) running.

Put the iPod into **DFU mode**: hold **Menu + Select (Center)** for ~12 seconds until the screen goes black and **keep holding for 2–3 extra seconds** after it shuts down so it stays in DFU instead of rebooting into Apple Mode.

Watch Terminal 2 until it prints a detected DFU device, then press **Ctrl-C** in Terminal 2 and immediately flash the bootloader (**never pass `--single`** — `--bl-inst` permanently installs the bootloader):

```sh
/path/to/mks5lboot --bl-inst /path/to/bootloader-ipod6g.ipod
```

Wait for the iPod to reboot into DenPod. Once DenPod has booted, go back to Terminal 1 and press **Ctrl-C** to stop `den_apple_monitor.py` so macOS resumes normal USB handling.

### Step 5: Launch DenPod Companion & Connect via USB

Copy `DenPod.app` into `/Applications/DenPod.app` (if downloaded, run `xattr -dr com.apple.quarantine /Applications/DenPod.app` once). Open it and plug the iPod in over USB while it is running DenPod:

```sh
open /Applications/DenPod.app
```

DenPod mounts as Journaled HFS+ and maintains `/denpod-index` on the device, so **always transfer and sync music through the DenPod Companion app** rather than manually dragging tracks in Finder. Companion is intended to replace Steps 2–4 in future releases.

