# ztOS for Samsung Galaxy Note9

**0.2.3-BETA-1.3 · SM-N960F · crownlte · Exynos 9810 · Linux 7.1**

ztOS on the Galaxy Note9: the **ztMETRO** shell, native apps and the Python/Qt
SDK on Arch Linux ARM, with Panfrost graphics and a Crown-specific device layer.
The interface, touch, media audio, Wi-Fi, NFC and basic cellular registration
have been exercised on the phone. This remains an **experimental port**, with
separate hardware limitations rather than a finished daily-driver release.

This port targets the tested **SM-N960F with 6 GB RAM and 128 GB storage**.
Other Note9 variants and board revisions have not been accepted by this port.

**Jump to:** [Status](#status) · [SIM Toolkit](#sim-toolkit) ·
[Screenshots](#screenshots) ·
[Known quirks](#known-quirks) · [Builds](#builds) ·
[Storage and boot](#storage-and-boot) · [Source map](#source-map)

## Status

These entries describe the installed prototype and accumulated physical tests.
A successful CI build verifies compilation and packaging, not hardware behavior.
Detailed evidence and earlier bring-up stages are in [BRINGUP.md](BRINGUP.md).
Status updated **2 December 2026**.

| Component | State | What has been confirmed / what remains |
|---|---|---|
| Boot and interface | Works | Kernel `7.1.0-ztos-crownlte-rescue` #16, ztMETRO and native apps; interface and touch physically confirmed after updates. |
| Display and touch | Works | Bootloader framebuffer at 1440 × 2960, Crown Y771 touch and graphical navigation. Native panel takeover and suspend remain separate work. |
| GPU | Partial | Mali-G72 MC18 with Panfrost/GLES. A coherent private Mesa 26.2.6 bundle plus runtime-on policy stopped user-observed black frames during the accepted test. Kernel runtime-PM is not fully repaired. |
| USB administration | Works | CDC-NCM network/DHCP, SSH and USB serial console. |
| Internal storage | Works | Read-only base image with a separate 32 GiB ext4 writable overlay inside Android USERDATA; persistence tested. Settings has a storage page. |
| Wi-Fi | Works | Association, saved connection and a Wi-Fi-bound HTTPS request tested. |
| Bluetooth | Partial | Controller, discovery, LG FP3 pairing and audio tested. Extended reconnection and playback reliability still need work. |
| Speakers | Works, startup validation pending | User-confirmed media tones and interface audio. PipeWire capture failure isolation and saved-call-route protection are installed. |
| Microphone | Works, startup validation pending | Local recording/playback physically confirmed. The microphone node is present after audio recovery; independent cold-start readiness still needs testing. |
| SIM and cellular | Partial | Primary SIM detection, PIN unlock and home/4G registration tested. New PIN management and scoped APN controls have native regression coverage; real PIN changes and extended network reliability are not yet accepted. |
| Calls and SMS | Incomplete | Call release/stale-state regression fixes are installed. Full two-way call audio is not enabled (`cp_vss=0`); end-to-end voice/SMS acceptance remains outstanding. |
| NFC | Works for tag reading | Physical NFC tag detection confirmed with the Crown initialization correction. |
| S Pen | Partial | Repeated pen/finger use confirmed after the recovery fix. Pressure, docking and longer cold-start/reliability tests remain. |
| Sensors | Partial | Live sensor streams, proximity and the Sensors app tested. The hub can still need a recovery-to-system cycle. |
| Haptics | Works | Physical vibration and OSIAL requests confirmed. |
| Notification LED | Works | Red, green and blue physically confirmed. |
| Battery and charging | Partial | Gauge reporting and requested 1 A current limits tested. Suspend, idle consumption and continuous thermal behavior need more validation. |
| SCORE | Partial | Native integer/fractional arithmetic tests passed; not a general application acceleration release. |
| microSD | Not usable yet | A private driver experiment detects the inserted card, but data reads time out. The experiment is unloaded; no card mount or formatting was performed. |
| Rear flashlight | Works, startup validation pending | Stock S2MPB02 GPIO torch path; physical light and on/off through the shell's Flashlight tile confirmed. Installed in the persistent kit with exact kernel/module identity checks. |
| Cameras / iris / GNSS | Unvalidated | No working camera, iris authentication or GNSS acceptance is claimed. |
| Suspend / Waydroid / dual boot menu | Not ready | Deep sleep, the matching Binder/Android kernel integration and an interactive boot selector remain separate tasks. |

## SIM Toolkit

The system SDK application replaces the old standalone SIM PIN window. Its
interface and touch, including the PIN/APN pages, are physically confirmed.
It provides:

- **stare**: SIM, operator, registration, technology, mobile data and the active APN.
- **rețea**: separate CS/PS/EPS registration, reported LAC/TAC and cell ID, observation age and APN source.
- **semnal**: reported RSSI and a local graph; at most 720 samples, collected every 15 seconds while the app is open.
- **opțiuni**: explicit mobile-data/airplane controls, re-registration, PIN management and APN editing.

PIN entry uses a masked numeric keypad. Unlock, change, enable and disable each
require an explicit submission; codes are not saved or automatically retried.
The app closes after an observed successful unlock. PUK is identified without
sending PUK guesses. PIN-setting operations have simulated-transport and UI test
coverage; no real SIM PIN was changed or disabled during installation.

The APN selector reads the installed carrier database, shows the modem's active
profile, and supports automatic or manual configuration. Newly saved manual
profiles are scoped to the current SIM network. Saving/reconnecting asks for
confirmation. Existing APN contents and the mobile-data preference were retained
when the new app was installed.

The app is cellular management/diagnostics; operator-provided SIM Application
Toolkit applets and proactive STK commands are not implemented by this UI.
See [the app source and tests](../../apps/sim-toolkit/README.md).

## Screenshots

<img src="screenshots/sim-toolkit-preview.png" width="280" alt="SIM Toolkit SDK dashboard preview">

SDK preview with sample data. The live Note9 interface and touch were confirmed
separately on the installed application; this image contains no device identities.

## Known quirks

- **Graphics:** the installed Mesa/runtime-on compatibility policy is part of the working setup. Holding the GPU active can increase idle power use. A new base/kernel must be accepted with its matched graphics and peripheral configuration.
- **Audio:** restoring a saved Earpiece route had started a phantom DSP call at boot. The saved-state guard removes that transient control; a microphone failure also no longer kills the playback server. The complete cold-boot path still needs acceptance.
- **Cellular:** PIN unlock and network registration are separate states. A ready SIM can still be searching or refused by the network. APN changes do not prove the reason for a registration refusal.
- **Browser:** nested web scrolling and heavy/video playback still need work; hardware video decoding is not established.
- **Sensor hub:** live streams after a recovery-to-system cycle do not establish independent cold-start reliability.
- **microSD:** no mount path is available yet. FAT/ext4 are built into the installed kernel; exFAT was built/loaded experimentally, without a successful card mount. NTFS support is not provided.

## Builds

[Build Note9 (crownlte)](https://github.com/smp971/ztOS/actions/workflows/build-note9.yml)
runs regression tests and builds the base system on native ARM64 GitHub runners.
The private BOOT pipeline builds Linux, uniLoader and a Samsung BOOT container
using an explicit allowlist of verified private inputs. BOOT artifacts and their
logs stay in the private repository. Public source changes request the matching
BOOT source revision automatically; active private kernel builds finish before
the next queued request.

| Output | What it contains |
|---|---|
| `crownlte-root.img.gz` | Compressed 10 GiB Arch Linux ARM / ztOS base image, including the Crown default SIM Toolkit app. |
| `SHA256SUMS`, `BUILD-INFO.json` | File checksums, source commit, version, Arch input identity and the precise build scope. |
| `crownlte-ci.img` | Private experimental BOOT with radios stage, persistent-state support and recovery fallback. |
| BOOT config, DTB and verification report | Kernel configuration and structural checks against the private Crown references. |

The first system and BOOT builds passed. The workflows never install images on
a phone. A newly built BOOT still needs its **matching rebuilt peripheral kit**
and physical acceptance before installation. It is not a complete ready-to-flash
release, and the general S9 installer/prebuilt BOOT is not an accepted Note9 path.

See [CI.md](CI.md) for workflow behavior, artifact retention, private-input
handling and native build requirements. Fresh public CI images use the upstream
initial login `zerone` / `toor`; installed-device accounts remain local.

## Storage and boot

The tested phone's UFS user LUN reports **127,943,049,216 bytes**, corresponding
to the 128 GB model. Current ztOS storage is file-backed:

```text
Android USERDATA (F2FS)
└── /unencrypted/ztos/
    ├── crownlte-root.img                 base system, mounted read-only
    ├── crownlte-state.img                32 GiB ext4 writable overlay
    └── crownlte-connectivity-kit.tar.gz  matched hardware/userspace additions
```

ztOS is the default test system. Original Android partitions and the existing
Lineage Recovery remain available, with original BOOT/recovery references kept
locally. An interactive Lineage/ztOS boot menu is **not implemented**.
Do not format USERDATA or replace partitions with a loop image. The storage
helper supports checked online growth of the state file; Settings → storage
shows the writable volume separately from the shared Android storage pool.

## Source map

| Path | Purpose |
|---|---|
| [`layer.sh`](layer.sh), [`vendor/ztos/`](vendor/ztos/) | Crown userspace policy and ztOSIAL device backends. |
| [`overlay/`](overlay/), [`tools/`](tools/) | Services, audio policy, SDK launchers, device helpers and diagnostics. |
| [`modules/nfc/`](modules/nfc/), [`modules/spen/`](modules/spen/), [`modules/torch/`](modules/torch/) | Optional Crown peripheral modules with kernel/configuration checks. |
| [`../../apps/sim-toolkit/`](../../apps/sim-toolkit/) | SDK SIM dashboard, signal history and explicit PIN/APN controls. |
| [`../../kernel/`](../../kernel/) | Device-tree generation and Crown touch/charging/kernel patches. |
| [`../../initramfs/`](../../initramfs/) | Loop-root/state setup and Crown shutdown/power helpers. |
| [`../../scripts/ci/`](../../scripts/ci/) | Public system build and private BOOT input/build tooling. |
| [`tests/`](tests/), [`../../ztmetro/modemd/tests/`](../../ztmetro/modemd/tests/) | Interface, parser, UI, PIN, APN, call-state and input regressions. |

This work builds on [ztOS](https://github.com/Zerone-Laboratories/ztOS), its S9
layer and the pinned [S9+ mainline port](https://github.com/SheroAbi/galaxy-s9plus-mainline-linux).
Device dumps, accounts, EFS/calibration and vendor inputs are kept outside the
public source tree. Historical hardware measurements and acceptance limits
remain in [BRINGUP.md](BRINGUP.md).
