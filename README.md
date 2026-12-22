# RTL8852AU-macOS

A macOS kernel extension (kext) for **Realtek RTL8832AU / RTL8852AU** USB Wi-Fi
adapters, ported from the Linux `rtl8852au` driver, with a menu-bar app.

Target hardware: **TP-Link Archer TX20U Plus** (USB `2357:013f`). The kext also
matches the other RTL8852AU/RTL8832AU adapters known to the Linux driver
(ASUS USB-AX56, D-Link DWA-X1850, TP-Link TX20UH, Buffalo, Elecom…), untested.
Tested on an Intel-based Mac / Hackintosh running macOS 26 (x86_64).

macOS sees the adapter as an **Ethernet card** (`enX`): DHCP, DNS and routing
work exactly as with a cable. The Wi-Fi part itself (scanning, joining, keys)
is handled by the kext and controlled from the **RTL Wi-Fi** app.

License: GPL-2.0, like the original Realtek driver.

---

## Status

| Step | What | Status |
|---|---|---|
| 1 | Detect the adapter, USB descriptors | ✅ |
| 2 | USB layer (registers, bulk transfers) | ✅ |
| 3 | Chip power-on + firmware (0.14.3.0) | ✅ |
| 4 | Passive scan, 2.4 + 5 GHz (38 channels, ~32 s) | ✅ |
| 5 | WPA2-Personal connection (CCMP) | ✅ |
| 6 | Ethernet interface, hardware-encrypted traffic | ✅ |
| 7 | Menu-bar app + settings window | ✅ |

### What works

- Network scan, with signal strength and security type.
- 802.11n/ac/ax (Wi-Fi 6): 40/80 MHz, 2 spatial streams, A-MPDU aggregation
  both ways; falls back to 802.11ac if the access point refuses 802.11ax.
  Measured on a Freebox (802.11ax, 80 MHz, USB 3): ~250 Mb/s download,
  ~140 Mb/s upload (the wired line gave ~350 / ~120 Mb/s the same day).
  2.4 GHz also tested (~150 Mb/s).
- USB 3: the chip always starts in USB 2 mode; the kext switches it to USB 3
  at startup (it disconnects and comes back ~2 s later, once per boot).
- USB aggregation (several frames per USB transfer, both ways) and
  asynchronous USB sending.
- WPA2-Personal (AES-CCMP), 4-way handshake, group key rekeying.
- Open networks (no password), untested so far.
- Scan while connected (the access point is told to hold our frames while
  the adapter visits other channels).
- Roaming: switches to a clearly stronger access point of the same network
  (5 GHz preferred). The app does it with the password from the Keychain,
  so only remembered networks roam.
- Survives unplugging and plugging the adapter back (reconnects by itself).
- Sleep (leaves the network cleanly, reconnects after wake) and hidden
  networks: untested so far.
- Regulatory rules follow the Mac's region (channels, DFS channels are
  listen-only).
- Live signal strength and current rate in the app and `rtlctl status`.
- The app checks GitHub once a day for a newer release (can be turned off;
  nothing about the Mac is sent).
- Data in both directions, encrypted and decrypted by the chip.
- DHCP address, internet without a cable (tested over IPv4).
- Prefers 5 GHz when the signal is good enough.
- Reconnects automatically at startup and when the router drops the link.
- Automatically ejects the adapter's built-in "installer CD" (see below).

### Current limitations

- **Speed:** sending A-MSDU aggregates is still to do.
- **Security:** WPA2-Personal and open networks only. No WEP, WPA3-only (SAE),
  WPA2/3-Enterprise or mandatory PMF. A router in "WPA2/WPA3 mixed" mode works.
- **Hidden networks:** joined by name ("Join Other Network…"), untested so far.
- A scan while connected takes ~12 s; latency rises during it.
- Roaming is a full reconnection (~2-3 s), no fast transition (802.11r).
- One adapter at a time.
- **Plug the adapter into a USB 3 port:** on a USB 2 port the adapter stays
  in USB 2 mode, every register access takes longer (a scan took 31 s
  instead of 6.5 s) and throughput is lower. `ioreg -p IOUSB -l | grep
  "Device Speed"` shows 3 when it runs in USB 3.

---

## Repository layout

```
RTL8852AU/              the kext
  RTL8852AU.cpp/.hpp      IOEthernetController, commands, state published in ioreg
  RtlUsbIo.cpp/.hpp       USB access (control, async bulk in, bulk out)
  RtlPower.cpp/.hpp       chip power-on
  osdep/                  OS layer for the Realtek code:
    osdep_macos.cpp         memory, locks, USB for the PHL
    osdep_sync.cpp          timers, deferred work, threads, events
    rtw_core_macos.c        PHL bring-up (like rtw_hw_init/start), scan, receive
    rtw_mlme_macos.c        authentication, association, WPA2, Ethernet <-> 802.11
    rtw_wpa_crypto.c        HMAC-SHA1, PRF, AES-128, AES Key Unwrap
realtek/phl/            Realtek code (PHL, HAL, MAC, BB, RF) taken from the Linux driver
app/RTLWiFi/            the "RTL Wi-Fi" app (Swift, AppKit + SwiftUI)
  Resources/*.lproj/      translations (Localizable.strings)
tools/rtlctl.c          command-line tool
third_party/rtl8852au/  original Linux driver (reference)
MacKernelSDK/           kernel headers (submodule)
```

---

## Building

Requirements: Xcode (for `clang`, `swiftc` and the macOS SDK).

```sh
git submodule update --init
make                 # build/RTL8852AU.kext
make app             # build/RTL Wi-Fi.app
make rtlctl          # build/rtlctl
```

The kext is built for x86_64. The app is ad-hoc signed (`codesign -s -`).

---

## Installing

### The kext (OpenCore)

1. Mount the boot EFI partition, e.g. `diskutil mount disk0s1`.
2. Copy `build/RTL8852AU.kext` into `EFI/OC/Kexts/`.
3. In `config.plist`, add a `Kernel > Add` entry:
   - `BundlePath`: `RTL8852AU.kext`
   - `ExecutablePath`: `Contents/MacOS/RTL8852AU`
   - `PlistPath`: `Contents/Info.plist`
   - `Enabled`: `true`
4. Shut the Mac down completely, then power it on.

Keep a copy of a working EFI before changing it.
[RESTAURER-EFI.md](RESTAURER-EFI.md) (in French) explains what to do if the Mac
no longer boots.

The kext depends on `IOUSBHostFamily`, `IONetworkingFamily`, `kpi.iokit`,
`kpi.libkern`, `kpi.mach` and `kpi.bsd` (no private KPIs).

### The app

With the installer from the release (`RTL-WiFi-<version>.pkg`): it puts
**RTL Wi-Fi** in `/Applications` and `rtlctl` in `/usr/local/bin`. It is not
signed with an Apple developer ID: the first time, right-click it and choose
**Open**. Or by hand:

```sh
make pkg        # build/RTL-WiFi-<version>.pkg
cp -R "build/RTL Wi-Fi.app" /Applications/
open "/Applications/RTL Wi-Fi.app"
```

Then turn on **Launch when the Mac starts** in its window.

---

## Usage

### With the RTL Wi-Fi app

- **Wi-Fi icon in the menu bar:** connection state, networks in range,
  disconnect, and "Wi-Fi Settings…".
- **Wi-Fi window**, in the style of System Settings:
  - the Wi-Fi switch;
  - the current network, with "Details…" (IP, channel, signal, MAC, traffic);
  - known networks and other networks, with "Search";
  - **Reconnect automatically** and **Launch when the Mac starts**.
- **Joining a network:** click its name, then type the password once.

The app is in English by default and translated into French, Spanish, Italian,
German, Portuguese and Dutch. It follows the macOS language.

Controlling Wi-Fi requires an **administrator account**: the kext rejects
commands from other accounts.

### Password and security

- The Wi-Fi password **never leaves the app** and never enters the kernel.
  The app derives the WPA2 key (PMK = PBKDF2-SHA1(password, SSID, 4096
  iterations, 32 bytes)) and sends only that key to the kext.
- Remembered passwords are stored in the user's **Keychain**
  (service "RTL8852AU Wi-Fi").
- The kext never publishes keys in the IOKit registry and wipes them on
  disconnect.

### Command line (`rtlctl`)

```sh
rtlctl status                                   # state, network, counters
rtlctl scan                                     # new search (admin), then the list
sudo rtlctl connect "Network name"              # prompts for the password
pbpaste | sudo rtlctl connect "Network name" -  # password from the clipboard
sudo rtlctl connect "Network name" --open       # network without a password
sudo rtlctl country FR                          # regulatory country (the app does it)
sudo rtlctl disconnect
```

---

## The adapter's "installer CD"

When powered on, the TX20U Plus shows up as a CD drive (`0bda:1a2b`, disk
"TP-Link") holding the Windows driver. Until that disk is ejected, the Wi-Fi
device (`2357:013f`) does not exist.

**The app ejects it automatically.** Without the app:

```sh
diskutil list external        # find the "TP-Link" disk
diskutil eject /dev/diskN
```

---

## Troubleshooting

The kext publishes its state in the IOKit registry:

```sh
ioreg -r -c RTL8852AU -l -w0 | grep '"RTL '
```

| Property | Meaning |
|---|---|
| `RTL Core Step` / `RTL Core Status` | chip bring-up (`6` / `0` = ready) |
| `RTL Scan State` | 0 idle, 1 pending, 2 running, 3 done, 4 failed |
| `RTL Network List` | networks seen (SSID, BSSID, channel, signal, security) |
| `RTL Link State Name` | idle, authenticating, associating, key exchange, connected… |
| `RTL Link Error` / `RTL Link Status Code` | failure reason, router's 802.11 code |
| `RTL Data TX` / `RTL Data RX` | data packets sent and received |
| `RTL BSD Name` | network interface (`enX`) |
| `RTL Log` | latest messages from the kext and the Realtek code |

Some state strings contain accented (French) text, which `ioreg` prints badly
in text mode. To read them:

```sh
ioreg -r -c RTL8852AU -a | plutil -extract 0."RTL Log" json -o - -
```

After a crash, kernel panic reports are in
`/Library/Logs/DiagnosticReports/Kernel-*.panic`.

---

## Technical notes

- **Realtek code:** the PHL runs unmodified, built with
  `CONFIG_RTL8852A CONFIG_USB_HCI CONFIG_PHL_ARCH CONFIG_CMD_DISP
  CONFIG_WIFI_6 CONFIG_RX_PSTS_PER_PKT`. Connecting follows the Linux driver's
  "no dispatcher" path (`CONFIG_STA_CMD_DISPR` not set).
- **Transmit:** the kext writes the 802.11 header and the CCMP header (packet
  number). The chip encrypts and appends the MIC (`sec_hw_enc`), like
  `fill_txreq_mdata()` on Linux.
- **Receive:** the chip decrypts but leaves the CCMP header and the MIC in
  place. The kext strips them, along with the LLC/SNAP header, and hands an
  Ethernet frame to macOS.
- **Deferred work:** every `thread_call` uses `THREAD_CALL_OPTIONS_ONCE`.
  Without it, a call re-armed while running starts a new thread, and the USB
  transmit work piled up threads until the kernel panicked with
  "thread_call group 'high' reached max thread cap".
- **5 GHz:** beacons don't always carry a channel element (DS Parameter Set).
  The channel is then read from the HT Operation element, and the listening
  channel is only used while scanning.

---

## Credits

- Original Linux driver and PHL/HAL code: Realtek (GPL-2.0).
- Kernel headers: [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) (acidanthera).
