# ztOS star2lte (Galaxy S9+, SM-G965F) — experimental bring-up

**Status: EXPERIMENTAL / UNTESTED.** CI can build artifacts; real hardware validation is required.

## What this adds

- `devices/samsung-star2lte/` device layer (scaffolded from `samsung-starlte`, with star2lte naming/manifest changes)
- installer/build/CLI/download support for `--target star2lte`
- device-aware boot build: `scripts/build-boot.sh ... --device star2lte`
- GitHub Actions workflow: `.github/workflows/build-star2lte.yml`

## Important warnings

- Do **not** flash blindly. Keep stock firmware, TWRP, EFS backup, and Odin/Heimdall restore path ready.
- `ztOS replaces Android user data`; flashing rootfs to USERDATA erases user data.
- EFS/modem/IMEI partitions must never be touched.
- The star2lte bring-up currently reuses the S9+ base DTS directly for boot bring-up and keeps many starlte assumptions as TODOs. This is intentional for a first artifact build, not proof of hardware support.

## Known TODOs / verify on SM-G965F

- Confirm `ro.product.device` value is exactly `star2lte` in TWRP/adb.
- Confirm BOOT/RECOVERY/USERDATA by-name mapping matches starlte assumptions (`sda10/sda11/sda25`).
- Provide `stock/STAR2LTE-RECOVERY.img` (TWRP/stock recovery reference) for correct boot image packing.
- Verify Wi-Fi/BT firmware and NVRAM for S9+ (current firmware files are starlte-oriented; `nvram.txt_r02a_b2` says STAR1 KR).
- Verify battery/capacity/charging profile (S9+ 3500mAh vs S9 3000mAh), display/panel, touch, sensors, modem, audio, haptics.
- Verify uniLoader/DTB/boot behavior on SM-G965F and recovery fallback.

## GHA artifacts

Run workflow **Build ztOS star2lte (experimental)** in GitHub Actions. It should produce:

- `ztos-star2lte-boot.img`
- `ztos-star2lte-root.img.zst`
- `ztos-star2lte-root.img.xz`
- `SHA256SUMS-star2lte.txt`

## Local build (requires heavy deps/submodules)

```bash
git submodule update --init --recursive
# prepare toolchain/linux-7.1/firmware as workflow does
scripts/build-boot.sh ztos-star2lte-boot --device star2lte --fallback recovery --power --touch --cpufreq --gpu --decon --wlan
installer/ztos build --target star2lte --fresh --password toor --user zerone
```

## Flashing (only after reviewing warnings)

Use TWRP on star2lte and installer target `star2lte`. The installer now checks `ro.product.device` and uses `ZTOS_DEVICE=star2lte` for flash scripts. Still verify partition mapping manually before first real flash.
