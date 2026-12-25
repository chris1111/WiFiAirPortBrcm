# WiFiAirPortBrcm

<img width="128" height="128" alt="WifiBar" src="https://github.com/user-attachments/assets/77251886-237a-41fb-b060-c87c2e1ace8f" />


Broadcom Wi-Fi for macOS 11 to 26, **in one single kext** (no root patch), with the Wi-Fi menu of macOS.

**[Download the latest release](https://github.com/chris1111/WiFiAirPortBrcm/releases/latest)** ·
[Web page](https://chris1111.github.io/WiFiAirPortBrcm/)

The kext is not a Lilu plugin: it contains the card driver and answers airportd itself: scan, connection with the password of
the keychain, signal, the Wi-Fi button. **Do not use this kext with SimpleBCM.kext, IOSkywalkFamily,
IO80211FamilyLegacy or AirportBrcmFixup.** Also, no kernel Block of `com.apple.iokit.IOSkywalkFamily`.

Tested on an HP EliteBook 840 G4 with macOS 26.7.4 and a BCM94360NG (BCM4360 rev 3, `106b:0117`): start of the card
(0.2.0), scan (0.3.0), Wi-Fi menu and WPA2 connection (0.5.0), 802.11ac at 5 GHz, 80 MHz, 780 Mb/s (0.6.0),
connected 18 seconds after the start (0.7.2).

In daily use since 0.12.3 on four machines: Wi-Fi, Bluetooth and AirDrop work, and Wi-Fi and Bluetooth come back after sleep.

| Machine | Card | macOS |
|---|---|---|
| HP EliteBook 840 G4 | BCM94360NG | 26 |
| HP ProBook 650 G1 | Azurewave AW-CE123H (BCM4352) | 26 |
| HP ProDesk 600 G1 | TP-Link Archer T6E (BCM4352) | 26, and 11 with 0.13.2 |
| Dell Optiplex 790 (Clover) | BCM943224HMS (BCM43224) | 13 |

## macOS versions

| macOS | |
|---|---|
| 11 | Works on 11.7.11 with a BCM4352 (ProBook 650 G1): WPA2, 802.11ac, 80 MHz (0.9.1). Every program may ask for a scan there, as with Apple's driver (0.9.3), and the vendor is "Apple" there: without it System Information leaves out the name and channel of the network, the country and the version (0.9.4). The requests and events of macOS 11 have a path of their own (`src/Legacy.cpp`). AirDrop works both ways since 0.13.2, on 11.7.11 with a BCM4352 (ProDesk 600 G1). `awdl0` needs two things from the driver there: its IPv6 address, by which AirDrop finds it, and the hardware address of each device around, which macOS 11 does not ask for on this link |
| 12 | The same path as macOS 11; not run yet. No AirDrop yet |
| 13 | The same path as macOS 11, with its longer blocks for the list of networks and the connection (0.11.1). On 13.6.7 the kext starts, scans and connects with WPA2, and the Internet works (0.11.2). AirDrop works (0.12.3) |
| 14, 15 | Not run yet, AirDrop neither |
| 26 | Works, AirDrop too |

In OpenCore, by card:

| Card | `MinKernel` | |
|---|---|---|
| BCM4352 (`43b1`, `43b2`) | `20.0.0` | macOS has no driver of its own for it. AirportBrcmFixup must be off: two drivers cannot share the card |
| BCM43224 (`4353`, `0576`), BCM43225 (`4357`) | `21.0.0` | macOS has no driver for them since macOS 12. Starts and scans on a real card (0.11.0) |
| BCM4360 (`43a0`) | `23.0.0` | On macOS 11 to 13 Apple's AirPortBrcmNIC drives this card; its Wi-Fi family and this kext cannot be loaded together. Checked on 13.7.8 |

## Installation

### OpenCore

1. Copy `WiFiAirPortBrcm.kext` to `EFI/OC/Kexts`.
2. Add it in `Kernel → Add`.
3. SIP can stay fully enabled.

### Clover

1. Copy `WiFiAirPortBrcm.kext` to `EFI/CLOVER/kexts/Other`.
2. Reboot.

## Use

No boot argument is needed; `wabrcm=0` leaves the card alone. The card starts about 3 seconds after
the kext loads and macOS does the rest.

The country stored in Apple's cards (`X2`) lets them only listen in the 5 GHz band. The driver takes the country
the access points around it name (802.11d) and uses the limits Broadcom's tables have for it. Radar channels
(52 to 144) are only listened to until a network is heard there.

Sleep: the card is stopped before and started again after waking, as after switching the machine on. The driver
then goes back to its network by itself.

AirDrop, macOS 11, 13 and later: works both ways with 0.10.6 on macOS 26.7.5, tested with an iPhone 17 on iOS 27.3.1 and
with a second iPhone. macOS 14 and 15 are not run yet. macOS 13 and the 802.11n cards are new in 0.12.0: with 0.12.1
an Optiplex 790 (BCM43224, macOS 13.6.7) received a picture from a ProDesk 600 G1 (BCM4352, macOS 26.7.5). With 0.12.2 and
the two Bluetooth settings below it sees the ProDesk and the iPhone and sent a file of 22 MB to the ProDesk. macOS 11 has
its own way and works both ways since 0.13.2 (ProDesk 600 G1); macOS 12 has no AirDrop with this kext yet. The Bluetooth of the Mac has to announce itself too, see below.

The kext makes `awdl0`, Apple's direct link between devices, by itself (`src/Direct.c`: frames, times and which device
leads; `src/Services.c`: the services announced in the frames; `src/Found.c`: on macOS 11, where Apple's driver did it,
the services of the others handed to macOS as Bonjour packets; `src/Air.cpp`: the interface and its work on the card).
The card has one radio: while AirDrop is used it shares its time between the network and the other devices, and the
network is slower. When AirDrop is not used the card stays on the channel of the network (0.11.3; on channels other
than 6, 44 and 149 it looks around for a short moment now and then). With `awdl0` down the network has all of it. `wabair=0` leaves AirDrop out.

### 2.4 and 5 GHz

When a network has the same name in both bands the kext takes the 5 GHz one if it is received with -68 dBm or better.
Connected in the lower band it looks for the upper one after a few seconds and changes over without a break of the
link (0.11.5, tested on a modelled card only). "Connection history" in the registry shows it.

### AirDrop with a BCM20702 or CSR8510 Bluetooth dongle

Tested with a Kinivo BTD-400 (`0a5c:21e8`) on macOS 26.7.5. macOS asks this chip for several Bluetooth announcements at
once, which it cannot do, and then sends none: the iPhone is never told, and sending from the Mac ends with "Failed".
Receiving on the Mac works without this. Run once in Terminal, then restart:

```
sudo defaults write /Library/Preferences/com.apple.MobileBluetooth.debug LE -dict-add SupportsMultipleAdvertising -bool false
```

If the Mac then sees the other devices only while an iPhone has AirDrop open, it needs this one as well:

```
sudo defaults write /Library/Preferences/com.apple.MobileBluetooth.debug LeBroadcaster -dict-add ConnectableAdvInt -int 160
```

With a single announcement macOS puts the data of AirDrop in the only place there is, but not its interval, takes the
place for unused and sends nothing ("Not Starting Connectable advertisement instance 0 ... an interval of 10240ms", then
"Failed to start advertising with result 101"). The setting gives that place an interval of 100 ms (160 x 0.625 ms). Needed
on an Optiplex 790 with macOS 13.6.7 and no Apple account, with the Kinivo and with the ORICO dongle below. The ProDesk
with macOS 26.7.5 works without it.

The settings stay after a restart. They belong to macOS, not to the EFI: do it again after a clean installation. To undo them:

```
sudo defaults delete /Library/Preferences/com.apple.MobileBluetooth.debug LE
sudo defaults delete /Library/Preferences/com.apple.MobileBluetooth.debug LeBroadcaster
```

An ORICO dongle (CSR chip, firmware v8891) needs the first one, too: without it this Mac did not hear the devices around and was not
seen by them (macOS 13.6.7, "LE_InitMultipleAdvertising failed" in the log). Other Bluetooth chips may not need it.

## Cards

| Chip | PCI | State |
|---|---|---|
| BCM4360 (BCM94360NG and others) | `14e4:43a0`, `4360` | Works on an EliteBook 840 G4, AirDrop too (0.12.3) |
| BCM4360 (Fenvi FV-T919, BCM94360CD) | `14e4:43a0` | Works with macOS 26.7.5: Wi-Fi, Bluetooth and AirDrop, confirmed by a user |
| BCM4352 (Azurewave AW-CE123H, DW1560, DW1550 and others) | `14e4:43b1` | Works on a ProBook 650 G1 with macOS 26.7.3 (802.11ac, 80 MHz; sleep too), AirDrop too (0.12.3) |
| BCM4352 (TP-Link Archer T6E) | `14e4:43b1` | Works on a ProDesk 600 G1 with macOS 26.7.5, AirDrop too |
| BCM4360, BCM4352 for 2.4 GHz only | `14e4:43a1`, `43b2` | Checked against Broadcom's code on a modelled card, not yet on a real one |
| BCM43224 (BCM943224HMS, HP `103c:1509`, and others) | `14e4:4353`, `0576` | New in 0.11.0, with an engine of its own (`engine-n/`): 802.11n, 2.4 GHz (20 MHz) and 5 GHz (since 0.11.6 with 40 MHz: up to 270 Mb/s sent and 300 received; before, 130 and 144). Where 40 MHz does not work the driver goes back to 20 MHz by itself. On an Optiplex 790 with macOS 13.6.7 it starts, hears the networks of both bands and connects with WPA2 and the Internet works (0.11.2). 0.11.3 gave the card 224 receive buffers instead of 32: 900 MB in 4.5 minutes instead of 6. Until 0.11.4 the access point was never told when the card left the channel for a scan: corrected in 0.11.5. With 40 MHz (0.11.6) 965 MB in 4 minutes |
| BCM43225 | `14e4:4357` | The same engine, 2.4 GHz only. Tested on a modelled card only |

The 802.11n cards answer to one address at a time. For AirDrop (0.12.0) the card carries the address of `awdl0` while it
is on a slot of the direct link, and its own one on the network, which keeps our packets meanwhile. Their encryption is
done by the processor.

Not yet: BCM43602 (`43ba`), BCM4350 (`43a3`) and BCM4356 (`43ec`), whose own firmware needs a third engine; BCM4313
(`4727`), BCM4331 (`4331`) and BCM4322 (`432b`); and the 5 GHz only variants (`43a2`, `43b3`).

Still to come: WPA3.

## Build

Double-click `build.tool` (Xcode or the Command Line Tools, Internet the first time). It downloads
Broadcom's Linux driver from Broadcom, checks it, and takes only the card's microcode and tables out
of it. The microcode of the 802.11n cards comes from the Linux firmware collection, checked the same way. At the end the folder `build` holds the kext and `check.tool`, nothing else.

### Release

The version is `CFBundleShortVersionString` in `Info.plist`. Change it and commit: GitHub builds the kext and publishes the release
`v<version>` with `WiFiAirPortBrcm.zip` (the kext, `check.tool`, `LICENSE`). The notes are the section of that version in
`CHANGELOG.md`, or the list of commits when there is none.

## Test

Use a test EFI on a USB key.

1. OpenCore or Clover: SimpleBCM, AirportBrcmFixup, WiFiAirPortBrcm11, IOSkywalkFamily, IO80211FamilyLegacy and AirPortBrcmNIC stay off, and
   the block of Apple's IOSkywalkFamily too.
2. Replace `WiFiAirPortBrcm.kext` by this one.
3. Set `MinKernel` as in the table above, start, choose the network in the Wi-Fi menu.
4. Put the machine to sleep for a minute, wake it, and wait for Wi-Fi.
5. `check.tool` (from the folder `build` or the release) writes `WAB-132.txt` on the Desktop; the number is the version.

## Parts

| Folder | Content |
|---|---|
| `src/` | The macOS driver (ours): PCI, interrupt, memory, scan, WPA2, network interface, answers to airportd |
| `engine/` | The card engine of [xZinio/bcm4360](https://github.com/xZinio/bcm4360) 1.2.2, changed for the BCM4352: front ends 7 and 10 (and 3, variant 3), power and noise detectors while Bluetooth is active, the real number of antennas |
| `engine-n/` | The engine of the 802.11n cards. `Card.c`, `Bus.c`, `Support.c`, `Ccmp.c` and `shim/` are ours (the start of the chip, packets, timers, encryption, the connection to `src/`); the register names in `shim/regs/` come from Linux (GPL-2.0) |
| `engine-n/smac/`, `engine-n/include/` | Broadcom's open driver brcmsmac from Linux 6.12 (ISC licence): the MAC and the radio; unmodified except one table bound in `phy/phy_n.c` and two headers of ours (`led.h`, `brcms_trace_events.h`) |
| `scripts/bcm4360-fwcut.py` | From the same project, unmodified |

## Publishing

GPL-2.0 (see `LICENSE`) for the source of the kext. The folders `broadcom/` and `build/` contain Broadcom's data and stay
out of the repository. The kext of a release contains Broadcom's microcode and tables: they remain Broadcom's property and are
not covered by the GPL.

## Credits and Sources

### Credits

To those who deserve it:

- **[chris1111](https://github.com/chris1111)**: the project
- **[xZinio](https://github.com/xZinio/bcm4360)**: the open BCM4360 engine, which drives the 802.11ac cards (GPL-2.0)
- **Broadcom**: brcmsmac, their open driver, which drives the 802.11n cards (ISC)
- **Michael Buesch, Hauke Mehrtens, Rafal Milecki and the Linux wireless developers**: bcma and brcmsmac in Linux
- **The [Open Wireless Link](https://owlink.org) project (TU Darmstadt)**: their public research on AWDL, the link AirDrop
  runs on. The code of it here is our own
- **Bootloader inject**: [Clover](https://github.com/CloverHackyColor/CloverBootloader) / [OpenCore](https://github.com/acidanthera/OpenCorePkg)
- **Claude** ([Anthropic](https://www.anthropic.com)): developed with the help of AI Claude

### Sources

| What | Where |
|---|---|
| Engine of the 802.11ac cards | [github.com/xZinio/bcm4360](https://github.com/xZinio/bcm4360) 1.2.2 |
| Engine of the 802.11n cards | [brcmsmac](https://github.com/torvalds/linux/tree/v6.12/drivers/net/wireless/broadcom/brcm80211/brcmsmac), Linux 6.12 |
| Facts about the bus in the chip | [bcma](https://github.com/torvalds/linux/tree/v6.12/drivers/bcma), Linux 6.12 |
| Data of the 802.11ac cards, downloaded by `build.tool` | [Broadcom's Linux driver](https://docs.broadcom.com/docs-and-downloads/docs/linux_sta/) 6.30.223.271 |
| Microcode of the 802.11n cards, downloaded by `build.tool` | [linux-firmware](https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git) |
| How the network part of macOS works | [xnu](https://github.com/apple-oss-distributions/xnu), Apple's open source |
| AWDL | [One Billion Apples' Secret Sauce](https://arxiv.org/abs/1808.03156), TU Darmstadt |
