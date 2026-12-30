#!/bin/bash
# box.sh ZTMETRO OUT-DIR TEST.py: a ztMETRO test, on a phone, in a box of its
# own: no buses, nothing of /run, /sys read only. The phone's own screen is not
# touched. APPS="..." are the programs the test starts:
#     APPS="ztfiles tests/chat-app.py" tests/box.sh ./ztmetro /tmp/files files-app.py
set -u
TEST=${3:?which test}
BIN=$(readlink -f "$1") OUT=$(readlink -m "${2:-/tmp/ztmetro-test}")
rm -rf "$OUT"; mkdir -p "$OUT/bin"
cp "$BIN" "$OUT/ztmetro"; [ -z "${APPS:-}" ] || cp $APPS "$OUT/bin/"; cp "$(dirname "$(readlink -f "$0")")/$TEST" "$OUT/"
printf '#!/bin/sh\necho "$*" >> /tmp/out/asked\n' > "$OUT/bin/systemctl"; printf '#!/bin/sh\necho "busctl $*" >> /tmp/out/asked\n[ ! -e /tmp/out/refuse ]\n' > "$OUT/bin/busctl"; printf '#!/bin/sh\necho "$1" >> /tmp/out/android\n[ "$1" != screen-off ] || sleep "$(cat /tmp/out/slow 2>/dev/null || echo 0.05)"\n' > "$OUT/bin/ztos-waydroid-power"; printf '#!/bin/bash\nfor f; do :; done\necho "$*" >> /tmp/out/recorder\ntrap "echo film > $f; exit 0" INT\n[ -e /tmp/out/broken ] && exit 1\nwhile :; do sleep 0.05; done\n' > "$OUT/bin/wf-recorder"
printf '#!/bin/sh\necho "$*" >> /tmp/out/theme\n' > "$OUT/bin/gsettings"; chmod 755 "$OUT/bin/"*
exec bwrap --unshare-all --die-with-parent --clearenv --ro-bind /usr /usr --symlink usr/lib /lib --symlink usr/bin /bin \
	--ro-bind /etc /etc --ro-bind /sys /sys --proc /proc --dev /dev --dev-bind /dev/dri /dev/dri \
	--tmpfs /tmp --bind "$OUT" /tmp/out --tmpfs /run --dir /tmp/run --dir /tmp/home --dir /tmp/ztrec \
	--setenv PATH /tmp/out/bin:/usr/bin --setenv HOME /tmp/home --setenv XDG_RUNTIME_DIR /tmp/run \
	--setenv WLR_BACKENDS headless --setenv WLR_RENDERER gles2 --setenv WLR_RENDER_DRM_DEVICE /dev/dri/renderD128 \
	--setenv ZTMETRO_SCALE "${SCALE:-1.5}" --setenv TZ UTC python3 "/tmp/out/$TEST"
