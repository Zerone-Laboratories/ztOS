# ztOS on the Galaxy Note 10+ (Exynos: SM-N975F, `d2s`)

An early port, on mainline Linux 7.3.8 with the Galaxy S10 tree of
[omnipha/linux-samsung-s10-exynos9820](https://github.com/omnipha/linux-samsung-s10-exynos9820)
and the patches here. **Tried on one phone only** (SM-N975F/DS). The Snapdragon
Note 10+ (SM-N975U, SM-N975W, SM-N9750) is a different phone: this does not work there.

| Part | State |
| --- | --- |
| Display | Works: the bootloader's picture, 1440x3040 |
| Brightness | Works in software: ztMETRO darkens the picture. The panel itself stays at the bootloader's level |
| S Pen | Works |
| Touch | Works, but little tried: the test phone's panel is damaged |
| Graphics | Works: panfrost, at the clock the bootloader leaves (156 MHz) |
| Wi-Fi | Works, 2.4 and 5 GHz (BCM4375, the phone's own firmware) |
| USB network, SSH | Work |
| Battery level | Works, read only |
| Charging | Works at 5 V: about 0.5 A into the battery from a computer, 1.3 A from a wall charger. No 9 V fast charging |
| Speakers | Both work, with a low volume limit (see below) |
| Restart | Works |
| Cameras | Main, ultra-wide and front, as raw 10-bit pictures (`kernel/camera.patch`, `camera/`). `camera/d2scam.py` makes OpenCV pictures of them, with exposure, white balance and focus in software: up to 240 a second from main and front, 112 from the ultra-wide, 60 from the main one's 4K mode at half size. Not a webcam for other apps yet |
| Not there yet | The panel's own brightness control, microphones, modem and calls, Bluetooth, telephoto and depth cameras, motion sensors, fingerprint, vibration, Android apps, suspend, processor clocks and idle states |

### Cameras

The sensors' register tables are Samsung's and not in this repository. Before `build-system.sh`, make
them from Samsung's published kernel source for this phone (the folder with `fimc-is-cis-2l4-setB.h`):

    devices/samsung-d2s/camera/make-sensor-files.py SOURCE-FOLDER build/d2s/sensors

Without them the phone works, but has no cameras. OpenCV programs also need `python-opencv` and
`v4l-utils`; `camera/opencv-demo.py` is an example.

## Before you start

- **This erases the phone.** It needs an unlocked bootloader (which trips Knox for
  good) and TWRP for `d2s`.
- Back up EFS, SEC_EFS and the other small partitions from TWRP first, and keep
  the copies private: they hold the phone's identity (IMEI).
- Only BOOT and USERDATA are written, found by name. VENDOR is read for Samsung's
  firmware, so leave it in place. None of that firmware is in this repository.
- The images of the Galaxy S10 are for a different chip. Do not write them.

## Build and install

On Linux, or on a Mac with Docker running:

```sh
devices/samsung-d2s/kernel/build-kernel.sh      # kernel, device tree, modules
devices/samsung-d2s/boot/build-boot.sh ztos     # build/d2s/boot-ztos.img
devices/samsung-d2s/build-system.sh             # build/d2s/system/root.img
devices/samsung-d2s/install.sh --erase-userdata # the phone in TWRP, on the cable
```

The account is `ztos`, password `ztos`; set `ZTOS_USER` and `ZTOS_PASSWORD` for
`build-system.sh` to change it. **SSH accepts that password on Wi-Fi too: change it.**
Over the cable the phone is 172.16.42.1.

Do not use the S9's scripts in `scripts/` (`flash-*.sh`): their partition numbers
are other partitions here.

## Sound needs your phone's calibration

Each amplifier runs Samsung's speaker protection, which needs values measured on
your own phone at the factory. Without them it reports false overheating, so
`d2s-sound` loads nothing until they are there. They are in SEC_EFS; from your
backup of it, on Linux:

```sh
for f in rdc_cal_r rdc_cal temp_cal; do
	debugfs -c -R "cat /cirrus/$f" sec_efs.img 2>/dev/null | tr -d '\0'; echo
done
```

Then on the phone, in `/etc/ztos/d2s-speaker-cal`, and restart:

```
Bottom RDC_CAL_R TEMP_CAL
Receiver RDC_CAL TEMP_CAL
```

The volume is limited to about 0.15 W a speaker (`vol_factor` in the driver).
Leave it: the protection's temperature reading is not dependable yet.

## Charging

The bootloader sets the charger up; its watchdog then stops it 80 s later.
`kernel/charge` answers the watchdog, and writes nothing else: voltage and current
stay the bootloader's. It does so only from 18 to 41 °C, below 100 %, and with
exactly the two sets of values the bootloader was seen to use. The stops at 41 °C
and at 100 % were tested off the phone only.

Plugged into a wall charger **before** the start, it charges faster.

## When something goes wrong

`d2s-gpu`, `d2s-wifi`, `d2s-sound` and `d2s-charge` each load one driver, and
leave it out at the next start if the phone stopped while it was new:

```sh
sudo d2s-sound status    # on, off and why
sudo d2s-sound on        # try it again at the next start
```

`d2s-heat-guard` switches the phone off at 85 °C. If ztOS does not start, hold
Volume down and Power, then start TWRP.
