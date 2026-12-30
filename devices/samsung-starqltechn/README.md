# ztOS on the Samsung Galaxy S9, Snapdragon (starqltechn)

The Snapdragon 845 Galaxy S9: **SCV38** (au/KDDI, Japan), **SM-G9600**
(China, Hong Kong, Taiwan) and the other models with an unlockable
bootloader. The US and Canadian Snapdragon S9 (SM-G960U, U1, W) cannot be
unlocked and cannot run this. The Exynos S9 (SM-G960F, N) is `starlte`, the
main ztOS port.

## Status

Tried on an SCV38 with a SIM in it (WindTre, Italy), mainline Linux 7.1.
**Works**: tried, and does what it should. **Partial**: some of it works; the
notes say what. **Untested**: written, not yet tried with real use.
**Not started**: nothing yet.

### Hardware

| Category | Feature | Status | Notes |
|---|---|---|---|
| Boot | Booting from internal storage (UFS) | Works | Samsung's bootloader, U-Boot, the kernel; if the root is not found, a rescue shell on USB |
| Display | Panel, 1440x2960 | Works | S6E3HA8 (DSI, MSM DPU) |
| Display | Brightness | Works | Samsung's AOR table, 573 steps |
| Input | Touchscreen | Works | S6SY761, multi-touch |
| Input | Power, volume and Bixby keys | Works | Bixby is `KEY_ASSISTANT` |
| Input | Vibration | Works | ztOSIAL's generic Haptics1 |
| Input | Notification light | Works | MAX77705 RGB: red while charging, green when full, a red blink at 15 % and below; colour and blink through ztOSIAL Lights1 |
| 3D | GPU | Works | Adreno 630 through freedreno |
| Power | Battery and charger | Works | MAX17042 gauge, MAX77705 charger |
| Power | Clock across reboots | Works | The PMIC's RTC with a saved offset ([`ztos-starq-rtc`](overlay/usr/local/sbin/ztos-starq-rtc)); the AP may not set it |
| Power | Sleep | Broken | Nothing asks for it: with the screen off the cores idle, the phone never suspends. Tried by hand (s2idle, on USB): brcmfmac times out entering D3 and stops it; without brcmfmac the phone goes to sleep and resets |
| Network | Wi-Fi | Works | BCM4361 B2 on PCIe (brcmfmac), the phone's own MAC address |
| Network | Bluetooth | Works | BCM4361 on UART6 at 3 Mbaud, the phone's own address; scanning, pairing and headphone audio tried |
| Network | Mobile data (4G) | Works | ModemManager over QRTR (1.24.2 with a use-after-free fixed: it crashed on data reconnects), NetworkManager; the access point from the SIM's operator |
| Network | USB networking to a computer | Works | RNDIS: 172.16.42.1 (the computer gets 172.16.42.2), plus a serial console |
| Modem | SIM, registration, signal | Works | 4G; EFS (IMEI, calibration) is never written |
| Modem | SMS | Works | Sending and receiving tried |
| Modem | Calls | Works | Placing and receiving calls with voice both ways, earpiece and speakerphone, mute, keypad tones; over 2G/3G (CSFB), as VoLTE needs Android's IMS stack. The mics reach the call through [`ztos-starq-call-uplink`](overlay/usr/local/sbin/ztos-starq-call-uplink) (q6voiced only prepares the voice PCM, and the codec's SLIMbus mic channels start with a started stream); without stock's DSP calibration the call's gains are the profile's: mics +26 dB, earpiece -3 dB |
| Audio | Speaker | Partial | WCD9340 and the MAX98512 pair, both speakers; media through PipeWire. Still a little quieter than stock: stock drives the speakers harder under Samsung's speaker management (Maxim DSM) on the DSP, which ztOS does not have. The amp is at its most (analog 18 dB, boost 10 V), and a filter on the speakers only ([`60-ztos-starq-speakers.conf`](overlay/etc/pipewire/pipewire.conf.d/60-ztos-starq-speakers.conf): high-pass, compressor, limiter) brings quiet and middle passages up to 20 dB louder with the peaks at full scale |
| Audio | Microphones | Works | Both digital mics record (bottom: DMIC0, top: DMIC2). What made them work: the codec's DMIC1 pins in the driven mode Samsung's audio HAL sets at boot ("DMIC1_CLK/DATA_PIN_MODE 0", [`patch-wcd934x.py`](kernel/patch-wcd934x.py)). Raw level, as stock's unprocessed path; stock adds +7 dB (DEC7/DEC8 Volume 91) for recordings |
| Audio | Wired headphones | Works | Media plays, a little quietly; the WCD9340's headphone output (UCM's Headphones) |
| Audio | Headset microphone | Broken | Its DSP port (SLIMBUS_1_TX) does not start; left out of the profile |
| Sensors | Accelerometer, light, proximity | Works | On the sensor DSP (SLPI), through hexagonrpcd, libssc and iio-sensor-proxy |
| Storage | microSD | Works | |
| Location | GPS | Untested | No fix in one try indoors; not tried outside yet |
| Camera | Cameras | Not started | No mainline drivers for the sensors |
| Other | Fingerprint, NFC/FeliCa, iris, heart rate | Not started | |

## How it is made

| | |
|---|---|
| Kernel | [sdm845-mainline](https://gitlab.com/sdm845-mainline/linux) 7.1-rc1 (`sdm845-7.1-rc1-r0`, the tree postmarketOS ships for this phone), postmarketOS's config plus [`kernel/ztos.config`](kernel/ztos.config) |
| Kernel patches | brcmfmac for the BCM4361 B2 and the MAX77705 USB-C switch, both from the [Galaxy S9+ mainline port](https://github.com/SheroAbi/galaxy-s9plus-mainline-linux); btbcm's quirk; the S6E3HA8 panel's AOR backlight (Samsung's table, as on the Exynos S9); device tree additions read from the SCV38's own stock tree: [`kernel/patch-dts.py`](kernel/patch-dts.py) |
| Boot | Samsung's bootloader starts U-Boot (2023.01-rc2 with postmarketOS's patches) from BOOT, which starts the kernel, its device tree and ztOS's boot stage from a FIT image: [`boot/build-boot.sh`](boot/build-boot.sh) |
| Boot stage | the S9's zboot ([`initramfs/init`](initramfs/init)): finds the `ZR_ARCH` root in USERDATA; if it cannot, a rescue shell on USB (serial and RNDIS network, telnet on 172.16.42.1) that saves its log to CACHE |
| Firmware | the phone's own, from its APNHLOS, MODEM, DSP, VENDOR and PERSIST partitions, mounted read-only at every boot ([`ztos-starq-firmware`](overlay/usr/local/sbin/ztos-starq-firmware)); Wi-Fi and Bluetooth addresses from EFS. Nothing is copied into the image and no partition is ever written |
| Modem, DSPs | qrtr, rmtfs (read-only: the modem's EFS copies are never written back), tqftpserv, msm-modem-uim-selection, hexagonrpcd, q6voiced and 81voltd, built from source at Alpine's versions ([`userspace/`](userspace/)); ModemManager |
| ztOSIAL | [`vendor/ztos/manifest.toml`](vendor/ztos/manifest.toml): generic backends, and [`starqltechn.py`](vendor/ztos/ial/starqltechn.py) for the sensors behind iio-sensor-proxy |

## Installing

Step by step, from the tools to the first start, upgrades and going back:
[**INSTALL.md**](INSTALL.md). In short:

> **This erases the phone.** Everything in its user data is replaced. Its
> identity (IMEI, modem calibration, Wi-Fi and Bluetooth addresses) and its
> sensor calibration are never written, and are backed up first anyway.
> Only BOOT and USERDATA are written; Android's other partitions stay, as
> ztOS loads the phone's firmware from them.

1. **Unlock the bootloader.** Android: Settings > About phone > Software
   information, tap Build number seven times; Settings > Developer options >
   OEM unlocking. The phone resets itself.
2. **Put TWRP in RECOVERY**: the official
   [TWRP for starqltechn](https://twrp.me/samsung/samsunggalaxys9qcom.html)
   (3.7.0_9-0, `.img.tar`), flashed with Odin in **AP**, *Auto Reboot*
   unticked. Download mode: power off, hold **Volume Down + Bixby** and plug
   the cable in, then **Volume Up**. When Odin says PASS, hold **Volume Down
   + Power** until the screen goes black, then at once **Volume Up + Bixby +
   Power**: TWRP. Do not let Android start, or it puts its own recovery back.
   In TWRP, *Cancel* the password question and *Keep Read Only*.
3. **Build and install.**

On **Linux** (Arch, or anything with the packages of [`docker/Dockerfile`](docker/Dockerfile); the installer's own phone steps are not yet tried on this phone, the Docker way below is):

```sh
devices/samsung-starqltechn/kernel/build-kernel.sh
installer/ztos install --target starqltechn
```

On **Windows** (Docker Desktop, from Git Bash; [Android platform tools](https://developer.android.com/tools/releases/platform-tools) for adb):

```sh
devices/samsung-starqltechn/docker/run.sh devices/samsung-starqltechn/kernel/build-kernel.sh
devices/samsung-starqltechn/docker/run.sh python3 installer/ztos build --target starqltechn --user <you> --password <password>
devices/samsung-starqltechn/docker/run.sh sh devices/samsung-starqltechn/scripts/root-chunks.sh build/ztos/starqltechn/root.img build/ztos/starqltechn/root-chunks
devices/samsung-starqltechn/docker/run.sh --export build/ztos/starqltechn/root-chunks build/ztos/starqltechn/stage/boot/ztos-starqltechn-boot.img
devices/samsung-starqltechn/scripts/backup.sh
devices/samsung-starqltechn/scripts/flash-root.sh build/ztos/starqltechn/root-chunks
devices/samsung-starqltechn/scripts/flash.sh BOOT build/ztos/starqltechn/stage/boot/ztos-starqltechn-boot.img
adb reboot
```

The root image is 10 GB, mostly empty: `root-chunks.sh` carries it out of
Docker as gzip pieces (about 2.3 GB) with the checksum of each, which
`flash-root.sh` writes as they are.

`backup.sh` saves EFS, the modem's partitions, persist, BOOT and the rest to
`stock/starqltechn/` (keep a copy of it). `flash-root.sh` writes USERDATA in
256 MiB pieces, each checked; run it again if the cable comes out and it
carries on. `flash.sh` reads BOOT back after writing it.

The first start takes a minute while the system grows to fill the storage.

## Upgrading

The Updates app (`ztos-update`) brings package updates. A new ztOS version
is a new root image, as its own parts are built into the image, and writing
it replaces USERDATA. [`scripts/upgrade.sh`](scripts/upgrade.sh) keeps the
user's data across it: every home (settings, files, Android's apps), Wi-Fi
networks, Bluetooth pairings, calls and messages, the access point, the SSH
host keys, the time zone and the password. Build the new version as above,
with the same `--user`, then:

```sh
devices/samsung-starqltechn/scripts/upgrade.sh save
# in TWRP:
devices/samsung-starqltechn/scripts/flash-root.sh build/ztos/starqltechn/root-chunks
devices/samsung-starqltechn/scripts/flash.sh BOOT build/ztos/starqltechn/stage/boot/ztos-starqltechn-boot.img
adb reboot
# once the new system shows its lock screen:
devices/samsung-starqltechn/scripts/upgrade.sh restore backups/starqltechn/ztos-data-<date>.tar.gz
```

`save` runs on the old system and `restore` on the new one, both over the
USB network; restore reboots the phone. The saved file holds Wi-Fi
passwords and messages, and stays in `backups/` (not in the repository).
Packages installed with `pacman` are not carried over: restore lists them,
to install again.

## Reaching the phone

- **USB serial:** a login on the phone's USB serial port: a COM port on
  Windows, `/dev/ttyACM0` on Linux (115200 baud).
- **USB network:** `ssh <you>@172.16.42.1` (the computer gets 172.16.42.2).
  The phone's USB network is RNDIS, not the other ztOS phones' NCM: Windows
  binds its own driver to it with no setup, and Linux and macOS take it too.
- **TWRP** is always one button combination away: power off (or hold Volume
  Down + Power), then Volume Up + Bixby + Power.

## Going back to Android

From TWRP: `devices/samsung-starqltechn/scripts/flash.sh BOOT stock/starqltechn/boot.img`,
then flash Samsung's firmware for the phone with Odin.
