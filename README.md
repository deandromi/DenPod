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
