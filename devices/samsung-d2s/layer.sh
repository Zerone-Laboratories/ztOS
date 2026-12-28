# The Galaxy Note 10+ (SM-N975F, d2s) device layer, run by the installer inside
# the build namespace after the GSI part, with $R (the root), $DEVSRC (this
# folder), $SRC (the repository), step, ch and cpin.
#
# What works so far: the picture (the bootloader's framebuffer, drawn by the
# processor), the S Pen, touch, USB, Wi-Fi, the
# speakers, the battery level, charging and the temperature sensors. The boot
# image is boot/build-boot.sh's; what may fail is in modules of its own, each
# loaded by a script that leaves it out after a start that did not finish.

step "adding the Galaxy Note 10+ device layer"
install -d "$R/vendor/ztos"
cpin "$DEVSRC/vendor/ztos/." "$R/vendor/ztos/"
chown -R 0:0 "$R/vendor"

install -d "$R/etc/ztos" "$R/etc/ztoscoru"
echo d2s > "$R/etc/ztos/target"

# The graphics driver (kernel/gpu.patch): modules, loaded by d2s-gpu, which goes
# back to software OpenGL when a start with it fails.
KREL=$(cat "$DEVSRC/gpu/modules/kernel.release")
for m in exynos9820-g3d gpu-sched panfrost; do
	install -Dm644 "$DEVSRC/gpu/modules/$m.ko" "$R/usr/local/lib/d2s-gpu/$KREL/$m.ko"
done
install -Dm755 "$DEVSRC/gpu/d2s-gpu" "$R/usr/local/sbin/d2s-gpu"
install -m644 "$DEVSRC/gpu/d2s-gpu.service" "$DEVSRC/gpu/d2s-gpu-watch.service" "$R/etc/systemd/system/"
install -m644 "$DEVSRC/gpu/session.env" "$R/etc/ztos/session.env"

# Wi-Fi (kernel/wifi.patch): modules, loaded by d2s-wifi with the same catch. The
# firmware is Samsung's: d2s-wifi copies it from the phone's own VENDOR partition.
for m in brcmutil brcmfmac brcmfmac-wcc pcie-exynos9820; do
	install -Dm644 "$DEVSRC/gpu/modules/$m.ko" "$R/usr/local/lib/d2s-wifi/$KREL/$m.ko"
done
install -Dm755 "$DEVSRC/wifi/d2s-wifi" "$R/usr/local/sbin/d2s-wifi"
install -m644 "$DEVSRC/wifi/d2s-wifi.service" "$DEVSRC/wifi/d2s-wifi-watch.service" "$R/etc/systemd/system/"
install -Dm644 "$DEVSRC/wifi/40-d2s-wifi.conf" "$R/etc/sysctl.d/40-d2s-wifi.conf"

# The battery level (kernel/gauge): only read. The S9's charging scripts are not
# in this layer.
install -Dm644 "$DEVSRC/gpu/modules/d2s-gauge.ko" "$R/usr/local/lib/d2s-gauge/$KREL/d2s-gauge.ko"
install -m644 "$DEVSRC/battery/d2s-gauge.service" "$R/etc/systemd/system/"

# Charging (kernel/charge): the charger's watchdog is answered, while the battery's
# level and temperature are right. Its voltage and current are never set.
for m in exynos_adc thermal-generic-adc d2s-charge; do
	install -Dm644 "$DEVSRC/gpu/modules/$m.ko" "$R/usr/local/lib/d2s-charge/$KREL/$m.ko"
done
install -Dm755 "$DEVSRC/charge/d2s-charge" "$R/usr/local/sbin/d2s-charge"
install -m644 "$DEVSRC/charge/d2s-charge.service" "$DEVSRC/charge/d2s-charge-watch.service" "$R/etc/systemd/system/"

# The speakers (kernel/audio.patch): modules, loaded by d2s-sound with the same
# catch, once /etc/ztos/d2s-speaker-cal has this phone's own calibration.
for m in cs_dsp snd-soc-wm-adsp snd-soc-cs35l41-lib snd-soc-cs35l41 snd-soc-cs35l41-i2c s10-abox-session snd-soc-s10-abox; do
	install -Dm644 "$DEVSRC/gpu/modules/$m.ko" "$R/usr/local/lib/d2s-sound/$KREL/$m.ko"
done
install -Dm755 "$DEVSRC/sound/d2s-sound" "$R/usr/local/sbin/d2s-sound"
install -m644 "$DEVSRC/sound/d2s-sound.service" "$DEVSRC/sound/d2s-sound-watch.service" "$R/etc/systemd/system/"
# it would put old settings over the ones d2s-sound makes
ln -sf /dev/null "$R/etc/systemd/system/alsa-restore.service"

# The cameras (kernel/camera.patch): modules, loaded by d2s-camera with the same
# catch. The sensors' files (camera/make-sensor-files.py) are Samsung's data: only
# in an image built where they were made.
for m in s10-s2mpb02 s10-s2mpb03 s10-isppre-clock s10-cis-clock s10-cam-bus mux-gpio videobuf2-common \
	videobuf2-memops videobuf2-v4l2 videobuf2-dma-contig ak7374 s5k-cis exynos9820-csis; do
	install -Dm644 "$DEVSRC/gpu/modules/$m.ko" "$R/usr/local/lib/d2s-camera/$KREL/$m.ko"
done
for f in "$DEVSRC"/gpu/modules/sensors/*.s5k; do
	[ ! -e "$f" ] || install -Dm644 "$f" "$R/usr/lib/firmware/samsung/s10/${f##*/}"
done
install -Dm755 "$DEVSRC/camera/d2s-camera" "$R/usr/local/sbin/d2s-camera"
install -m644 "$DEVSRC/camera/d2s-camera.service" "$DEVSRC/camera/d2s-camera-watch.service" "$R/etc/systemd/system/"
# "import d2scam" for OpenCV programs (needs python-opencv and v4l-utils)
for p in "$R"/usr/lib/python3.*/site-packages; do
	[ ! -d "$p" ] || install -m644 "$DEVSRC/camera/d2scam.py" "$p/d2scam.py"
done
install -Dm755 "$DEVSRC/gpu/modules/libd2scam.so" "$R/usr/local/lib/d2s-camera/libd2scam.so"
install -Dm755 "$DEVSRC/camera/opencv-demo.py" "$R/usr/local/share/d2s-camera/opencv-demo.py"

cat > "$R/etc/ztoscoru/components" <<'COMP'
# ztOSCOR-U on the Note 10+: none of the S9's hardware daemons.
# kind|id|argument|title
session|ztapps||App list
COMP

cat > "$R/etc/fstab" <<'FSTAB'
# Root is found by label, never by a partition number
LABEL=ZR_ARCH  /  ext4  rw,noatime,errors=remount-ro  0  1
binder  /dev/binderfs  binder  defaults,nofail  0  0
FSTAB

# The shared recovery scripts keep a counter on the S9's CACHE, /dev/sda21.
# Here sda21 is KEYDATA: they get no partition at all, and then never reboot
# in a loop (three attempts are taken as used up).
for f in ztos-auto-recover ztos-fs-recovery-reset; do
	sed -i 's|^cache_mount() {$|cache_mount() {\n\treturn 1	# Note 10+: no partition but the root is ever written|' "$R/usr/local/sbin/$f"
	sed -i 's|/dev/sda21|/nonexistent|' "$R/usr/local/sbin/$f"
	grep -q 'Note 10+: no partition' "$R/usr/local/sbin/$f" || { echo "$f: cache_mount not found" >&2; exit 1; }
done
if grep -rnE '/dev/(sd[a-z]|block/)' "$R/usr/local/sbin" "$R/usr/local/bin" "$R/usr/lib/ztos" "$R/etc/systemd" 2>/dev/null; then
	echo "a fixed partition is named above: not on this phone" >&2
	exit 1
fi

sed -i -e 's/Galaxy S9 Arch Linux ARM/Galaxy Note 10+ ztOS/' -e 's/"starlte"/"d2s"/' "$R/usr/local/sbin/zboot-usb-gadget"

# The computer on the cable gets 172.16.42.2 by itself.
cat > "$R/etc/systemd/system/d2s-usb-dhcp.service" <<'UNIT'
[Unit]
Description=An address for the computer on the USB cable
After=zboot-usb-gadget.service
Requires=zboot-usb-gadget.service

[Service]
ExecStart=/usr/bin/dnsmasq --keep-in-foreground --conf-file=/dev/null --port=0 --interface=usb0 --bind-dynamic --dhcp-range=172.16.42.2,172.16.42.2,255.255.255.0,1h --dhcp-option=3 --dhcp-option=6 --dhcp-leasefile=/run/d2s-usb-dhcp.leases
Restart=on-failure
RestartSec=3

[Install]
WantedBy=multi-user.target
UNIT
install -d "$R/etc/NetworkManager/conf.d"
printf '[keyfile]\nunmanaged-devices=interface-name:usb0\n' > "$R/etc/NetworkManager/conf.d/20-d2s-usb.conf"

# Nothing slows this kernel's processor down when it is hot, so the phone
# switches off instead. No sensor at all counts as hot.
cat > "$R/usr/local/sbin/d2s-heat-guard" <<'GUARD'
#!/bin/sh
HOT=85000
bad=0
while :; do
	t=$(cat /sys/class/thermal/thermal_zone*/temp 2>/dev/null | sort -n | tail -n 1)
	if [ "${t:-999999}" -ge "$HOT" ]; then bad=$((bad + 1)); else bad=0; fi
	if [ "$bad" -ge 3 ]; then
		echo "<2>d2s-heat-guard: ${t:-no sensor}: switching off" > /dev/kmsg
		sync
		systemctl poweroff || systemctl poweroff --force
		sleep 60
	fi
	sleep 3
done
GUARD
chmod 755 "$R/usr/local/sbin/d2s-heat-guard"
cat > "$R/etc/systemd/system/d2s-heat-guard.service" <<'UNIT'
[Unit]
Description=Switch the phone off when it is too hot

[Service]
ExecStart=/usr/local/sbin/d2s-heat-guard
Restart=always
RestartSec=1

[Install]
WantedBy=multi-user.target
UNIT

DEVICE_UNITS="zboot-usb-gadget zboot-firstboot d2s-usb-dhcp d2s-heat-guard d2s-gpu d2s-gpu-watch d2s-wifi d2s-wifi-watch d2s-gauge d2s-sound d2s-sound-watch d2s-camera d2s-camera-watch d2s-charge d2s-charge-watch"
# zrnperfd sets processor clocks; Android needs a network for its image and a GPU
DEVICE_OFF="zrnperfd waydroid-container ztos-waydroid-images"
