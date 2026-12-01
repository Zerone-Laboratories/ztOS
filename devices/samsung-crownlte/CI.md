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

## Private BOOT build

The reusable `build-note9-boot.yml` workflow builds the kernel, uniLoader and
`crownlte-ci.img` in a **private caller repository**. It refuses to run in a
public repository. The public workflow's final job updates `source-ref.json`
and the reusable workflow's pinned source commit in that repository, after
the system image and regressions succeed. A dedicated
write deploy key, stored as `CROWN_BOOT_REQUEST_KEY`, is restricted to that one
private repository; `CROWN_BOOT_INPUTS_REPOSITORY` identifies it. The public job
uses sparse checkout for those two text files and never downloads the private
firmware archive. Kernel, initramfs, verifier and pinned driver-source changes
also trigger the Note9 workflow.

The input archive contains exactly the recovery packaging reference, the Crown
board DTB and four verified Wi-Fi/Bluetooth firmware files. Its preparation
helper takes explicit paths, checks the Crown board and firmware hashes, and
does not search or copy an entire backup. Extraction accepts only the listed
regular files, bounded sizes and matching checksums. No EFS, calibration,
accounts or writable state are part of the archive.

The private builder pins Linux v7.1 by commit and the S9+ driver source through
the public repository's submodule. BusyBox comes from the signed native Ubuntu
package and is checked for static ARM64 linkage. The existing Crown builder
uses radios/persistent-state mode with recovery fallback, then runs
`verify-crownlte.py` against the private references. BOOT, its config, DTB,
command line, verification report and build metadata remain private artifacts.

The resulting BOOT is a new experimental kernel build, not a hardware-accepted
release. A rebuilt matching peripheral kit and physical boot acceptance are
still required. The workflow never flashes the phone or replaces its working
BOOT or persistent state.
