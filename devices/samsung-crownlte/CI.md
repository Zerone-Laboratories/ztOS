# Note9 GitHub Actions

The **Build Note9 (crownlte)** workflow runs on `main` and `codex/note9-*`
pushes that change the OS or Crown sources. Pull requests run regression tests.
After the workflow is on a repository's default branch, it can also be started
from Actions → Build Note9 (crownlte) → Run workflow, selecting a source branch.

The first job exercises the Crown Python interfaces, NFC parser, saved-audio
guard, isolated PipeWire capture failure, native call/SIM state and S Pen packet
handling without a phone. Image compilation is gated on these tests.

The image job uses a native `ubuntu-24.04-arm` runner and the existing Crown
root builder, rather than QEMU on x86. It downloads an Arch Linux ARM rootfs
and verifies its signature against the pinned build key before extraction;
pacman retains package signature checking. The job builds ztMETRO, its native
applications, the SDK and the Crown userspace layer from the selected commit.
It verifies the completed ext4 image and uploads:

- `crownlte-root.img.gz`: the compressed 10 GiB base system.
- `SHA256SUMS`: hashes for every delivered file.
- `BUILD-INFO.json`: source commit, version, Arch input hash and build scope.
- `README.txt`: requirements and initial public login (`zerone` / `toor`).

Test reports and the image build log are separate artifacts. Retention is seven
days. Runs on the same branch replace an older in-progress build. There is no
automatic GitHub Release, tag creation, phone connection or installation.

This workflow currently builds the **Crown base system**, not a complete
hardware release. It does not publish private stock BOOT/DTB, firmware, EFS,
calibration, saved logins or the installed phone's writable overlay. The advanced
prototype still needs its separately matched Crown BOOT and hardware kit.
The private Mesa compatibility bundle also remains separate; a new rootfs must
receive the validated graphics policy before being accepted on the test phone.
Do not install an S9 BOOT image or treat a green CI result as hardware acceptance.

A complete kernel/BOOT and peripheral-kit build needs a separate private-input
pipeline for the verified board reference and vendor files. Those inputs must
not be taken from `device-backups/` or uploaded to public CI artifacts.
