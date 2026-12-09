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


## Step 0 - Build

```sh
cd /path/to/DenPod

# Every host suite and the repository checks (optional, but this is what "tested" means)
make test
make checks

# The companion app and the privileged helper
make -f mk/companion.mk companion-app COMPANION_CONFIG=release

# Every device artifact at once (bootloader, firmware, .part, manifest, hashes)
make -f mk/tools.mk tools-release-local
```

`tools-release-local` produces:

```text
/path/to/DenPod/build/release/bootloader-ipod6g.ipod
/path/to/DenPod/build/release/firmware.bin
/path/to/DenPod/build/release/firmware-ipod6g-dev.part
/path/to/DenPod/build/release/denpod-update-manifest
/path/to/DenPod/build/release/SHA256SUMS.txt
```

The device images need the pinned `arm-elf-eabi-gcc 9.5.0`, looked up in
`$HOME/.rockbox-toolchain/bin` by default. `make -f mk/tools.mk tools-pin`
reports which pin this tree was measured with. To sign with a real key:

```sh
make -f mk/tools.mk tools-release-local DEN_RELEASE_KEY_DIR=/path/to/denpod-release-key
```

The bootloader and the firmware must be signed with the same key. The default
is the public development key.

## Step 1 - Find the iPod and take a raw backup

Connect the iPod and identify the **whole disk**, not a partition:

```sh
diskutil list
diskutil info /dev/disk4   # replace disk4 with your iPod's disk
```

Check the name, size and that it is an external physical disk, and make sure it
is **not `disk0`** (the macOS startup disk). Then take the raw backup:

```sh
mkdir -p /path/to/backup

# Unmount every volume on the disk
diskutil unmountDisk /dev/disk4

# Raw image of the WHOLE disk (rdisk = raw device, faster)
sudo dd if=/dev/rdisk4 of=/path/to/backup/ipod-raw.img bs=1m

# Keep the hash; the first install needs it
shasum -a 256 /path/to/backup/ipod-raw.img
```

Or through the helper, which runs the same `dd` but validates the path (the
destination must end in `.img`):

```sh
sudo /path/to/DenPod/build/companion/DenPod.app/Contents/Helpers/DenPodHelper \
  raw-image disk4 /path/to/backup/ipod-raw.img
```

**Stop here if `diskutil info` says this is the startup disk, or if the backup
is not complete.**

## Step 2 - First installation: create the partitions (blank or repurposed iPod only)

This is the only place the project may format or erase. It wipes the disk, so
it requires a verified backup: the helper checks the SHA-256 of the backup file
before it does anything.

```sh
sudo /path/to/DenPod/build/companion/DenPod.app/Contents/Helpers/DenPodHelper \
  prepare-new-device disk4 "iPod" \
  <sha256-from-step-1> /path/to/backup/ipod-raw.img
```

Internally that is exactly:

```sh
diskutil partitionDisk /dev/disk4 MBR \
  "Free Space" DENBOOT 128M \
  "Free Space" DENSTATE 64M \
  JHFS+ "iPod" R
```

That is: MBR, an unformatted 128M boot partition, a 64M state partition, and the
rest as the HFS+ music volume. This is the only step that replaces the
partition table.

## Step 3 - Flash the bootloader over DFU

```sh
brew install dfu-util
```

Put the iPod into DFU: connect the cable, hold **Menu + Center** until the
screen goes dark (about 8-10 seconds), then keep holding until the screen
**stays dark**. Quit Finder, Music and Apple Configurator first. Also kill Apple Device Manager processes in the background: 
sudo launchctl bootout system/com.apple.usbmuxd; killall -9 AMDS AMPDevicesAgent AMPDeviceDiscoveryAgent MobileDeviceUpdater 2>/dev/null 
If the Apple logo appears on the iPod, you released too late or too early; try again.

```sh
# Confirm the DFU device is visible
/opt/homebrew/bin/dfu-util -l
```

The helper accepts only `.dfu`, `.bin` and `.img`, while the build artifact is
named `.ipod`. Copy it first:

```sh
cp /path/to/DenPod/build/release/bootloader-ipod6g.ipod \
   /path/to/DenPod/build/release/bootloader-ipod6g.img

sudo /path/to/DenPod/build/companion/DenPod.app/Contents/Helpers/DenPodHelper \
  dfu-flash /path/to/DenPod/build/release/bootloader-ipod6g.img
```

Directly with dfu-util (which does not care about the extension) is the same:

```sh
sudo /opt/homebrew/bin/dfu-util -a 0 -D /path/to/DenPod/build/release/bootloader-ipod6g.ipod
```

**Keep the cable connected until the flash finishes.** The device then starts by
itself with the new bootloader.

## Step 4 - Write the firmware to the boot records

The write target is sector `0x4000` (decimal **16384**) of the whole disk. The
helper accepts only a decimal sector number, never `0x4000`.

```sh
# Claim the disk
sudo /path/to/DenPod/build/companion/DenPod.app/Contents/Helpers/DenPodHelper \
  unmount disk4

# Write (.part or .img; 16384 = 0x4000)
sudo /path/to/DenPod/build/companion/DenPod.app/Contents/Helpers/DenPodHelper \
  install-firmware disk4 \
  /path/to/DenPod/build/release/firmware-ipod6g-dev.part 16384
```

Internally:

```sh
dd if=/path/to/DenPod/build/release/firmware-ipod6g-dev.part \
   of=/dev/rdisk4 bs=512 seek=16384 conv=sync
```

Before writing, confirm the image starts with `DENPBOOT`:

```sh
xxd -l 16 /path/to/DenPod/build/release/firmware-ipod6g-dev.part
```

To build the `.part` from the ELF yourself:

```sh
python3 /path/to/DenPod/tools/image/den_fw_pack.py \
  --elf /path/to/DenPod/build/firmware/firmware.elf \
  --objcopy "$HOME/.rockbox-toolchain/bin/arm-elf-eabi-objcopy" \
  --out-part /path/to/DenPod/build/firmware/firmware-ipod6g-dev.part \
  --part-origin records --dev --quiet
```

Note: in USB sync mode the iPod presents only the music volume, not the whole
disk. The app then correctly says to write the iFlash card through a card
reader. Use the reader in that case and run the same `install-firmware` command
against that disk.

## Step 5 - Restart and add music

- The companion sends the restart; manually you can disconnect the cable and
  let the device start again.
- **Music goes through the companion**, not `cp`: the companion writes the
  audio files and `denpod-index` to the HFS+ volume. Copying files alone gives a
  volume without a library index.

```sh
# Check the artifacts afterwards
cd /path/to/DenPod/build/release
shasum -a 256 -c SHA256SUMS.txt
```

