# Development

This page tells how to build discfw and how to change it. To install a ready image with the flasher app, refer to the [README](../README.md#install).

## Source layout

```
Makefile                  downloads and patches Buildroot, then runs it (output in output/, with MAINLINE=1 in output-mainline/)
configs/disc_defconfig    the Buildroot configuration
package/                  our Buildroot packages: libdisc, discd, discsys, discui, discrtp, lvgl, libldac, font-droid-fallback
src/common/               libdisc: settings, key/value protocol, paths, text helpers, EQ, MPD database reader, unit tests
src/discd/                discd (DAC, charger), discctl, the ALSA hook libdisc_hook.so, discreset
src/discsys/              discsys (system policy), the discfw command
src/discui/               discui (LVGL UI), unit tests
src/discrtp/              discrtp (RTP receiver), unit tests
board/disc/               rootfs overlay (init scripts, helpers), post-build and post-image scripts, ABI check
patches/buildroot/        patches for Buildroot itself
patches/packages/         patches for Buildroot packages (MPD, mdnsd, gesftpserver, shairport-sync, BlueZ, bluez-alsa, LVGL, glib, linux-headers, brcm-patchram-plus)
scripts/                  PC tools: USB shell, test without flashing, PC build and tests
scripts/device/           test scripts, installed on the player in /usr/libexec/discfw-test/
test/                     PC UI tests (pytest): harness, scenario tests, crawler, monkey
mainline/                 second BR2_EXTERNAL for make MAINLINE=1: Linux 7.4 (disc-linux), discjump, radio firmware, kernel dev scripts (MAINLINE.md)
docker/Dockerfile         build image for scripts/docker-build
docker/hosttest.Dockerfile  PC test image for scripts/host-test --container
docs/                     this documentation
```

## Flash partitions

The player has 256 MiB of NAND flash memory in 8 partitions. Linux calls each partition an MTD (memory technology device). Linux gives the partitions numbers from 0: `/dev/mtd0` … `/dev/mtd7`. discfw writes only `mtd2` and its own folder on `mtd7`. All other data stays FiiO's. To go back to the stock firmware, write the stock `mtd2` again.

| Partition | Name | Size | Contents | Used | discfw |
|---|---|---|---|---|---|
| `mtd0` | uboot | 2 MiB | FiiO's boot loader (SPL with the RAM settings) | first, at each boot | never written |
| `mtd1` | kernel | 8 MiB | FiiO's Linux 4.4.94 kernel | normal boot | never written |
| `mtd2` | rootfs | 128 MiB | root file system (squashfs, read-only) | normal boot | **the discfw image** (approximately 25 MiB) |
| `mtd3` | kernel2 | 8 MiB | recovery kernel | recovery boot, when `mtd5` asks for it | never written |
| `mtd4` | rootfs2 | 25 MiB | recovery root file system | recovery boot | never written |
| `mtd5` | ota | 1 MiB | update state: the boot loader reads it to select a normal boot or a recovery boot | each boot | never written |
| `mtd6` | mac | 1 MiB | data for this one player | | never written; **do not erase it** |
| `mtd7` | userdata | 83 MiB | UBIFS, mounted at `/usr/data`: stock settings and discfw state | | only `/usr/data/discfw` |

- `/dev/mtdblock_bbt_ro2` is a read-only view of `mtd2` that skips bad blocks. The kernel boots from it.
- To write `mtd2`, use the flasher app (`flasher-app/`):
  - `discfw-flasher install` writes the image in mask-ROM mode.
  - `discfw-flasher update` writes only the changed blocks while discfw runs on the player. Refer to [Test without flashing](#test-without-flashing).
- Before a write, the flasher checks the image file (`flasher-app/crates/core/src/image.rs`):
  - It accepts a FiiO root file system only if its length and SHA-256 agree with the V2.57 or V2.73 root file system. After the data, the file must contain only zeros.
  - Any other image must be squashfs 4.0 with LZO compression, because the stock kernel mounts only LZO.
  - The file must contain all of its squashfs data. The data must fit in 96 MiB (768 blocks).
  - The image must contain `/linuxrc`, `/sbin/init`, `/etc/inittab`, `/usr/sbin/chroot` and the folders `/oldroot` and `/usr/data`. Line 1 of `/etc/discfw-release` must start with `discfw`.
  - For `update`, the image must also contain `/usr/sbin/discflash`.
- FiiO's systems (V2.57, V2.73 and the recovery system) contain mtd-utils 2.1.1. Its `nanddump` and `nandwrite` skip bad blocks by default:
  - A `nanddump` of a full partition with bad blocks is shorter than the partition.
  - The `-s` offset of both tools includes bad blocks. If bad blocks are before it, the same offset in the image is 128 KiB lower for each bad block. To count only good blocks, add `--skip-bad-blocks-to-start`.
- FiiO's V2.73 can start third-party apps from the microSD card. An app can write its own recovery system to `mtd4`. Then the flasher refuses the player, because `mtd4` is not recovery 18. If the files in `mtd4` are different, discfw does not load them ([FiiO files](STOCK_KERNEL.md#fiio-files-discfw-uses)).
- For NAND data (page size, block size, bad blocks), refer to [HARDWARE.md](HARDWARE.md#flash).

## Build

You must have:

- A Linux PC (x86_64) with approximately 11 GB of free disk space.
- The [Buildroot host tools](https://buildroot.org/downloads/manual/manual.html#requirement-mandatory), gcc 10 or newer and `curl`.

On Debian or Ubuntu, install these packages:

```
sudo apt install build-essential bc bzip2 cpio curl file git patch perl python3 rsync unzip wget xz-utils
```

If you have only Docker or Podman, refer to [Build in a container](#build-in-a-container).

```
git clone https://github.com/olegantonyan/discfw.git
cd discfw
make
```

The first build can take 1 hour. `make` downloads all the files that it uses:

| Input | From |
|---|---|
| Buildroot 2026.02.3 | buildroot.org |
| The source code of all packages (MPD, BlueZ, LVGL, …) | their upstream sites, through Buildroot |

The build puts these files in `output/images/`:

- `rootfs.squashfs`: the discfw image, for the flasher app.
- `sha256sums.txt`.

The image contains no FiiO file. discfw loads the FiiO files at boot from the recovery partition of the player. Refer to [Blobs and stock firmware](../README.md#blobs-and-stock-firmware).

Details:

- `make` downloads Buildroot 2026.02.3 into `dl/` and checks its SHA-256. Then it applies `patches/buildroot/`, loads `configs/disc_defconfig` and builds into `output/`. All downloaded files go to `dl/`. Keep `dl/` between builds.
- `make br-<target>` runs any Buildroot target, for example `make br-discui-rebuild`, `make br-menuconfig`, `make br-legal-info`. `make menuconfig` and `make savedefconfig` also work.
- Buildroot does not track dependencies. If the configure options of a package change, run `make br-<pkg>-dirclean` before the rebuild.
- ccache is on. The cache is `~/.buildroot-ccache`, and the container uses the same cache.
- `board/disc/check-abi.sh` makes the build fail if an ELF file is not NaN2008 + FP64. `post-build.sh` makes the build fail if the image contains a `.ko` file or a radio firmware file. The exceptions are the files of the Linux 7.4 build: `/usr/lib/discfw/kernel/` and the Cypress Wi-Fi firmware from linux-firmware.
- `board/disc/post-image.sh` makes the build fail if `rootfs.squashfs` is larger than 96 MiB. It also writes `sha256sums.txt`.
- `make flasher` builds the flasher app (`flasher-app/target/release/discfw-flasher`, Rust 1.95 or newer).
- `make flash-full` and `make flash-update` build, then run `discfw-flasher install` or `discfw-flasher update` with `rootfs.squashfs`. They use the flasher from `make flasher` if it exists, else `discfw-flasher` from `PATH`. To use another flasher, set `FLASHER`.
- `make MAINLINE=1` (also with any target above) builds the image with Linux 7.4 into `output-mainline/`: the same rootfs plus `/usr/lib/discfw/kernel/` ([MAINLINE.md](MAINLINE.md)). `scripts/docker-build` passes `MAINLINE` on.

### Forks

- Set your GitHub repository (`owner/name`) in `BR2_DISCFW_REPO` in `configs/disc_defconfig`. The About page, its QR code, `/etc/os-release` `HOME_URL` and the update check use it. On GitHub, `build.yml` builds the flasher app with the repository that runs the workflow.
- To remove the update over Wi-Fi, delete the line `BR2_PACKAGE_DISCFW_OTA=y` from `configs/disc_defconfig`. The image then has no `curl`, no CA certificates and no update helper, and Settings → About → Version opens the changelog.

Patches:

| Patch | Reason |
|---|---|
| `patches/buildroot/0001-package-mpd-do-not-require-headers-5.6` | MPD builds and operates with the 4.4 headers. |
| `patches/buildroot/0002-package-bluez-alsa-add-ldac` | Builds bluez-alsa with LDAC (`--enable-ldac`). |
| `mpd/0001-alsa-set-period-time-before-buffer-time` | The stock driver accepts only some buffer sizes ([STOCK_KERNEL.md](STOCK_KERNEL.md#audio-pcm-and-routing)). |
| `mpd/0002-alsa-reopen-instead-of-prepare-after-stop` | The stock DMA driver keeps a stale pointer after a stop. |
| `mpd/0003-cue-fix-gaps-appended-sheets-quotes-and-track-artist` | In EAC "gaps appended" sheets, MPD connected tracks to the previous file. Unmatched quote marks cut titles. Tracks had no artist. |
| `mpd/0004-cue-convert-legacy-charsets-and-find-renamed-files` | MPD reads sheets that are not UTF-8 (`charset`, `auto` = CP1251 or CP1252). It finds FILE names with a different letter case or suffix, a Windows path, or only the same track number. |
| `mpd/0005-decoder-scan-aifc-and-mp2` | MPD scans `*.aifc` and `*.mp2` files. |
| `mpd/0006-update-expose-embedded-cue-sheets-as-directories` | Embedded sheets become tracks in the database, as `.cue` files do. MPD uses 1 sheet for each file. MPD makes no null call for playlist plugins without a stream reader. |
| `mpd/0007-update-keep-what-a-cancelled-walk-did-not-visit` | If MPD stopped during a scan, for example at power-off, it deleted all entries that the scan did not get to. |
| `mpd/0008-player-skip-crossfade-between-album-tracks` | The command `crossfade_skip_album 1` plays the next track of the same album gapless, without crossfade or MixRamp. `status` shows `xfade_skip_album`. MPD does not save it: discsys sets it at each connection. |
| `mpd/0011-player-seek-current-song-by-id` | The command `seekcurid <songid> <time>` seeks the song that plays only while it is still the current song; otherwise it does nothing and succeeds. A `status` and then a `seekid` let a stop or a skip from another client in between lose: `seekid` started playback again or changed back to the song. |
| `mdnsd/0001-nsec-for-missing-aaaa` | mdnsd answers AAAA queries with NSEC, because the player has no IPv6. |
| `gesftpserver/0001-v3-clamp-times-skip-unstatable-entries` | A bad timestamp or an entry that the server cannot read stopped the SFTP session. The patch limits SFTP v3 times to 0..UINT32_MAX. Sysfs and tmpfs files from before discfw sets the clock have the date 1960. READDIR skips entries that `lstat` rejects, for example some exFAT entries. |
| `shairport-sync/0001-alsa-reopen-instead-of-prepare-after-flush-or-underrun` | The stock DMA driver keeps a stale pointer after a stop. Thus the AirPlay flush at the start of playback stopped the output, and there was no sound. |
| `bluez5_utils/0001-a2dp-clear-local-sep-stream-after-rejected-setconf` | After bluez-alsa rejected the configuration of Bluetooth headphones, BlueZ kept the stream on that local endpoint. Each subsequent codec change to that endpoint failed with "Device or resource busy" (upstream ef54133). |
| `bluez5_utils/0002-a2dp-discover-remote-endpoints-on-every-connection` | BlueZ kept the codecs of Bluetooth headphones in its cache permanently. It did not ask again when the headphones connected first, and a known SEP kept its cached codec. Removal of the device did not clear the cache. Thus LDAC did not appear after you turned it on in the phone app for the headphones. Now each connection asks again, and only the last used codec pair comes from the cache. |
| `bluez5_utils/0003-a2dp-reverse-discover-after-the-setconf-reply` | With 0002, BlueZ asked for the codecs of the headphones before it replied to their SetConfiguration. The Sennheiser MOMENTUM True Wireless 4 then never opened the audio channel. The Lenovo thinkplus LP23 does not answer if BlueZ asks after the channel is open. Now BlueZ asks immediately after the reply. |
| `bluez5_utils/0004-avdtp-fix-use-after-free-in-connection-lost` | If Bluetooth headphones did not answer the codec request, bluetoothd crashed when it closed the connection (upstream 43de1ef). |
| `bluez-alsa/0001-a2dp-aac-accept-old-rfa-channel-bits` | The Lenovo thinkplus LP23 asks for AAC stereo with the old reserved channel bits set. These bits now mean 5.1 and 7.1. bluez-alsa rejected the request. If the LP23 connected first, it stayed without audio. |
| `lvgl/0001-canvas-drop-the-buffer-not-the-pointer-field` | The canvas destructor gave the address of its buffer pointer to the image cache. This caused "invalid magic" errors when the About QR code closed. The qrcode destructor now also clears the freed pointer. |
| `libglib2/0001-meson-link-test-statx` | uClibc-ng declares `statx`, but the 4.4 headers do not have it. |
| `linux-headers/0001-scripts-unifdef-rename-constexpr` | A build fix for gcc 15 (C23) on the PC. |
| `brcm-patchram-plus/0001-wait-with-pause-not-sleep-uint-max` | The tool waits with `pause()` instead of a long `sleep()`. |
| `brcm-patchram-plus/0002-wait-250-ms-for-the-firmware-to-boot` | The tool waits 250 ms after Launch RAM, as Linux `btbcm` does. Without the wait, the chip lost the reset, and the tool sent it again only after 4 s. |

### Build in a container

Only Docker or Podman is necessary:

```
scripts/docker-build
```

The script runs `make` in a Debian 12 container as your user. It mounts the checkout at the same path in the container. If you give arguments, it runs that command, for example `scripts/docker-build make br-discui-rebuild`. `dl/` and `output/` stay on the PC. If Podman is installed, the script uses Podman. `DISC_ENGINE=docker` selects Docker.

A PC build and a container build cannot use the same `output/` (or `output-mainline/`). To change from one to the other, run `rm -rf output`.

### Builds on GitHub

`.github/workflows/build.yml` does these tasks:

- It builds the image in the container (`scripts/docker-build`).
- It builds the flasher app for macOS and Windows for a release, when there is no nightly release, or when `flasher-app/` (not only `*.md` files) changed since the flasher in the nightly release. Otherwise, the new nightly release gets the flasher files of the previous one. A hidden line in the notes of the nightly release records the source of its flasher files.
- It does a check of the image with a command-line build of the flasher for Linux.
- It builds the Linux 7.4 image (`MAINLINE=1`), except for a release. That image stays in the artifacts of the run.

On each push to `master`, the result replaces the [nightly release](https://github.com/olegantonyan/discfw/releases/tag/nightly). The release contains the image `discfw-DATE-COMMIT.squashfs`, the flasher files and `sha256sums.txt`. The image is the `rootfs.squashfs` of the build. Its date and commit come from its `/etc/discfw-release`.

The workflow also runs on each pull request, with an image from the commit of the pull request. You can also start it manually on any branch: Actions → build → Run workflow, or `gh workflow run build.yml --ref BRANCH`. For these runs, the files stay in the artifacts of the run, and the release does not change. GitHub keeps `dl/` and ccache in its cache between runs. A push or a pull request that changes only `*.md` files and `docs/` starts no build and no tests.

`.github/workflows/flasher-packages.yml` builds the Linux packages of the flasher with [omnipackage](https://omnipackage.org) (`flasher-app/.omnipackage/`). It builds them for each configured distribution, for x86_64 and aarch64. It publishes them to the [nightly package repository](https://repositories.omnipackage.org/discfw-flasher/nightly/install.html). It runs on each push to `master` that changes `flasher-app/` (not only `*.md` files), or manually. Its `.env` file (signing key, storage credentials) comes from the `OMNIPACKAGE_DOTENV` secret.

### Releases

The firmware version is in the file `VERSION`. To make a release, set the version in `VERSION` and the date of its section in `CHANGELOG.md`. Then publish a release on GitHub: Releases → Draft a new release. Make a new tag on `master` with the same version, for example `1.0.0`. The build does not read the tag. Copy the section from `CHANGELOG.md` into the release notes.

When you publish the release, both workflows start:

- `build.yml` builds the image with the version from `VERSION`, and the flasher app for macOS and Windows from the same commit. It adds these files and `sha256sums.txt` to the release. This takes approximately 40 minutes. Until then, the flasher app ignores the release, because it has no image.
- `flasher-packages.yml` publishes the Linux packages of the flasher app to the [stable package repository](https://repositories.omnipackage.org/discfw-flasher/stable/install.html).

Only a build with `DISCFW_RELEASE=1` reads `VERSION`. `build.yml` sets this variable for a published release. All other builds are nightly builds:

| | Release `1.0.0` | Nightly build |
|---|---|---|
| `/etc/discfw-release`, line 1 | `discfw 2026-12-10T12:00:00Z abc1234 1.0.0` | `discfw 2026-12-06T16:00:02Z 0bfd510` |
| Settings → About → Version | `1.0.0 · abc1234` | `2026-12-06 16:00 UTC · 0bfd510` |
| `/etc/os-release` `VERSION`, mDNS TXT `version` | `1.0.0` | The build time |
| Image file | `discfw-1.0.0.squashfs` | `discfw-20261206-0bfd510.squashfs` |

The flasher app has a different version: `version` in `flasher-app/Cargo.toml`. It does not use `VERSION`.

After a release, set `VERSION` to the next version at once. Nightly builds compare their `VERSION` with releases: a nightly build of `1.0.2` counts as older than release `1.0.2` and newer than release `1.0.1`.

Each release and the nightly release also get `ota.txt`, the file that the update over Wi-Fi reads. `build.yml` uploads it after all other files, so the player never sees a release without its image:

```
name=discfw-1.0.1.squashfs sha256=… size=25862144 built=2026-12-10T10:02:11Z commit=def5678 version=1.0.1
```

`built`, `commit` and `version` are line 1 of `/etc/discfw-release` in the image. Stable: the player installs a newer `version` (semver). Nightly: a newer `built` with a different `commit`. Releases without `ota.txt` (1.0.0 and older nightly builds) are not offered: they cannot complete an update over Wi-Fi.

A version that you release must read the data in `/usr/data/discfw` of the previous release. If its update fails, the player goes back to the previous release with the same data.

### Nightly builds

Each push to `master` makes a nightly build. Nightly builds have the newest changes, before a release.

- The image `discfw-DATE-COMMIT.squashfs` and the flasher app for macOS and Windows are in the [nightly release](https://github.com/olegantonyan/discfw/releases/tag/nightly).
- The Linux packages of the flasher app are in the nightly package repositories for [x86_64](https://repositories.omnipackage.org/discfw-flasher/nightly/install.html) and [aarch64](https://repositories.omnipackage.org/discfw-flasher/nightly-aarch64/install.html). Use them in place of the stable repositories.
- To download the newest nightly image in the flasher app, select **Download the newest image from GitHub**, select **Nightly** and click **Download**.
- In a terminal, use `--nightly` in place of the image file: `discfw-flasher install --nightly` or `discfw-flasher update --nightly`.

## Design

Each subsection gives a design choice and the reason for it.

### CPU flags and C library

- CPU flags: `BR2_mips_32r5` + NaN2008 + FP64, `-ffp-contract=off`.
- C library: uClibc-ng 1.0.57 with **32-bit `time_t`**, kernel headers 4.4.302.

Reason for the CPU flags: the FPU supports only IEEE 754-2008, and the stock user space is FP64 and NaN2008. Buildroot has no XBurst2 option.

Reason for the C library: kernel 4.4 does not have the 64-bit-time ioctls for ALSA and input. musl always uses 64-bit time. glibc with NaN2008 must have headers 4.5 or newer.

### Init

- BusyBox init and mdev.
- `/linuxrc` runs `/sbin/init`.
- If a one-time test boot is set, `/linuxrc` loop-mounts `/usr/data/discfw/boot/rootfs.sqfs` and changes the root to it.

Reason: the stock boot loader gives `init=/linuxrc`. If a failure occurs before the change of the root, the player boots the NAND image. A RAM copy of the root file system was tried and removed. Without swap, its 17 MB (14.5 % of RAM) stay in RAM permanently.

### System policy

`discsys` (GLib) controls these functions:

- buttons
- screen power: backlight, `bl_power`, panel and touch sleep, display engine scan-out
- power profiles and low battery
- settings, volume and the library scan policy
- Wi-Fi and Bluetooth

It uses a line protocol on `/run/discsys.sock`. The command is `discfw`.

Reason: buttons, volume, power-off and screen timeouts operate while the UI does not run or restarts.

### Audio

- Path: MPD → ALSA `disc` (a `hooks` PCM over `hw:0,3`) → `libdisc_hook.so` → `discd`.
- On `hw_params`, the hook sets the DAC rate and unmutes the DAC.
- On `hw_free` or close, the hook sends `release`. Then discd mutes the DAC after 500 ms, unless a new stream unmutes it first.
- MPD: `format "*:32:2"`, the DAC rates in `allowed_formats`, `period_time 40000`. MPD resamples other rates to 44.1 kHz.

Reason: each ALSA client gets the correct DAC state. When a client opens the PCM at the same rate as before, discd does not access the DAC.

### DAC

- `discd` opens `/dev/cs43131` and `/dev/cs43131c` one time and keeps them open.
- A rate change sets the rate on chip A, then on chip C.
- `audio.balance` and `audio.filter` use the ioctls of the stock driver. discd sends the filter ioctls only when the value is different from the default. On Linux 7.4, discd sets the ALSA controls of the 2 chips.
- `audio.dre`: the DRE ioctl of the stock driver writes to an incorrect register. Thus discd writes the DRE registers through `/dev/i2c-3`, each time it opens the DAC and when the setting changes. It mutes the DAC during the change. On Linux 7.4, discd sets an ALSA control.

Reason: when discd opens the nodes, the driver runs the full init.

### USB DAC bridge

- In `discuac`, a capture thread reads the gadget into a 1 s ring buffer.
- The main thread opens `disc` (or `disc_spdif24`, `disc_spdif176`, `disc_spdif192`) at the measured rate.
- The main thread drops or repeats single frames to keep 30 ms in the buffer. This corrects a drift of up to 500 ppm.

On Linux 7.4, the PC selects the rate, and the gadget sound card shows it in the control `Capture Rate`. If this control exists, `discuac` reads it each 20 ms and does not use the measured rate.

Reason: the stock kernel guesses the rate of the PC incorrectly, so `discuac` measures it. To open the DAC at a new rate takes approximately 200 ms. At 384 kHz, this is longer than the buffer of the gadget lasts. Measured: 3 % CPU at 384 kHz. The clock of the test PC was 244 ppm fast at 44.1 and 48 kHz.

### Output routing

In Player mode, discsys (`output.c`) enables 1 MPD output:

- `USB`, if discd reports that an external USB DAC is ready.
- If not, `BT`, while a bluez-alsa A2DP PCM exists. discsys keeps `BT` for 6 s through a codec change or a lost link, while the Bluetooth headphones stay connected.
- If not, `DAC`.

More rules:

- A single command list enables the new output and disables the other outputs. MPD pauses during the change and then continues.
- If an output is lost, discsys pauses or continues on the subsequent output in the priority list. The settings `audio.pause_usb_loss` and `audio.pause_bt_loss` select this. discsys also continues after MPD pauses because of an error.
- For 3 s after the start, discsys does not change to an output with a lower priority. During this time, MPD restores its outputs and Bluetooth starts.

Reason: a single component decides the output. Thus the volume, the EQ, the toasts and the power-down of the internal DAC use the same decision.

### USB host

In Player mode only, discd (`usbhost.c`) does these steps every 250 ms (1 tick):

- If `typec_state` is `AttachedSource` for 2 ticks, discd sets the role to `host`.
- discd looks for the first sound card with `usbid` and a playback PCM. When the same sound card stays for 2 ticks, discd renames it `DiscUSB` and probes its mixer.
- If the sound card went away while the cable stayed attached, it must stay for 7 ticks instead of 2. This is because a plug that moves while you remove it enumerates the DAC again.
- The mixer probe looks for a playback dB range of ≥ 30 dB. It tries PCM, Master, Headphone and Speaker first.
- On a detach, discd sets the role to `device` and turns off the 5 V (`_IO('I',0x29)`).
- If the device is not a sound card, or no sound card comes in 10 s, discd sets the role to `device`. The 5 V stays off until you disconnect the device.
- discsys sends the volume (`usbvol`) and keeps MPD at 100. discd sets the control in dB with the curve of the internal DAC.

On Linux 7.4, `tcpm` in the kernel sets the role and the 5 V, and discd only reads the role. The other differences are in [MAINLINE.md](MAINLINE.md#one-user-space-two-kernels).

Reasons:

- The kernel turns on the port power when a sink attaches, but it never turns it off ([STOCK_KERNEL.md](STOCK_KERNEL.md#usb-host)).
- The fixed card id gives ALSA a stable name, whatever the card index is.
- discd opens the mixer for each change. Thus discd never holds the sound card when the sound card goes away.

### USB buttons

- While an external USB DAC is ready, discsys (`usbkeys.c`) opens each `/dev/input/event*` on the USB bus that has a media key. It scans again 2 s after that.
- It maps the kernel key codes (`KEY_VOLUMEUP`, `KEY_PLAYPAUSE`, `KEY_NEXTSONG`…).
- It counts the pushes of the play-pause key itself. It repeats a volume key while you hold it.

Reason: DACs, dongles and USB-C headsets send the standard HID consumer usages. The kernel maps them to the same key codes for all devices. Remotes with 1 button let the player count the pushes, and not all devices repeat a held key.

### Shutdown

`S95audio stop` pauses MPD and keeps the position. Then it stops MPD and powers down the internal DAC.

Reason: there is no pop at power-off.

### Charge limit

`discd` controls the charge limit every 5 s ([STOCK_KERNEL.md](STOCK_KERNEL.md#charger-sgm41513)).

Reason: the stock ioctls also set a 2.4 A input limit. When the player is not connected to a power source, discd turns on the charger. Thus, if `discd` stops, it does not block the charge.

### Kernel modules

The kernel modules are stock modules from the recovery partition (`/fiio`). discfw loads them with the parameters of V2.57 ([list](STOCK_KERNEL.md#fiio-files-discfw-uses)).

### UI

`discui` uses LVGL 9.6, linked statically. It has:

- its own fbdev flush with 180° rotation
- its own touch reader and gestures
- a `poll()` loop that sleeps while the screen is off
- list rows that it recycles
- cover art in a worker thread (libjpeg-turbo DCT scaling, libpng)
- DejaVu Sans through tiny_ttf for names with accents

Reason for the 180° rotation: the panel is installed upside down.

### Formats

MPD decodes FLAC, MP3 (mpg123), Ogg and Opus, WAV and AIFF (libsndfile). It also uses ffmpeg with only the AAC, ALAC, APE, WavPack, WMA and TTA decoders.

Reason: this gives the stock formats without a full ffmpeg.

### USB gadget

`S14usbgadget` makes a configfs gadget that is specific to the boot mode. It reads the mode from `/run/discfw.mode`.

| Mode | Gadget |
|---|---|
| Player, Bluetooth receiver, AirPlay receiver, RTP receiver | ACM (device class `0xef/02/01`, IAD). Thus Windows binds its built-in `usbser.sys`. |
| USB storage | ACM + `mass_storage` on `/dev/mmcblk0` |
| USB DAC | `uac2` only. `discuac` sends its audio to the internal DAC. On Linux 7.4, the gadget has 8 fixed rates and no volume control. |

Reason: FiiO's kernel removes all other functions from a configuration with `uac2`. Also, it is not safe to unbind `uac2` during a stream. Thus `S14usbgadget` builds each gadget one time for each boot, and a mode change occurs through a restart. `S13data` reads `mode.next` one time. If `mode.next` is not there, it reads `mode.default`.

### S/PDIF

With `audio.spdif` on, MPD plays to `hw:0,4` (DMA4 → `LO2_MUX`) at 24-bit and ≤ 192 kHz. On Linux 7.4, the device is `hw:0,1` (DMA2). discd keeps the internal DAC powered down.

The volume of S/PDIF is the MPD software mixer (`mixer_type "software"`), and discsys keeps it in `vol.spdif`. discsys sends no volume to discd while S/PDIF is on, so the DAC keeps `vol.dac`. When the setting changes, discsys loads the other volume and sends it to MPD before MPD restarts. Without this, the 100 % of S/PDIF could go to the headphones.

Reason: this is the same as the stock firmware. The 3.5 mm jack carries S/PDIF while the DAC amplifiers are off.

### Bluetooth receiver

Boot mode `btrx`:

- bluez-alsa operates as an A2DP sink (SBC, AAC, aptX, aptX HD).
- `bluealsa-aplay` plays into `default` (→ `disc`) with no software volume.
- MPD sleeps.
- discsys monitors the connected phone (A2DP Source UUID). It uses the `MediaPlayer1` of the phone for the track and the controls. It uses the transport `Volume` of the phone for the DAC volume.

Reason: this is the same path as in USB DAC mode. discd gets the rate from the hook, and the internal DAC attenuates only one time. The player cannot receive LDAC, because the build has no LDAC decoder.

### AirPlay receiver

Boot mode `airplay`:

- shairport-sync 4.3.7, built for AirPlay 2 (OpenSSL, avahi, D-Bus interface).
- nqptp for PTP timing (UDP 319 and 320).
- avahi-daemon replaces mdnsd for mDNS.
- The ALSA output goes into `default` (→ `disc`) or `disc_spdif24`: 44.1 kHz S32, periods of 2048 frames in a 16384-frame buffer, precision timing, `interpolation = "basic"`.
- The volume of the sender is a software attenuation (`volume_range_db = 60`, `dasl_tapered`).
- MPD sleeps. Wi-Fi is always on, and Bluetooth is off.
- `mode-run` writes `/run/shairport-sync.conf`. The name comes from `net.airplay_name`, and the device ID comes from the Wi-Fi MAC.
- discsys (`airplay.c`) reads `org.gnome.ShairportSync` over D-Bus: `Active`, `RemoteControl.PlayerState`, `ClientName` and `Metadata`.
- The keys of the player set the DAC volume (`vol.airplay`), separately from the volume of the sender.
- The sleep timer calls `DropSession`.
- AirPlay 1 senders operate through the classic fallback of shairport-sync.
- Patch `shairport-sync/0001`: a flush or an underrun opens the PCM again. Without the patch, the stale DMA pointer ([STOCK_KERNEL.md](STOCK_KERNEL.md#audio-pcm-and-routing)) stopped the output, and there was no sound.

Reasons:

- Only avahi can publish `_airplay._tcp` and update its TXT records. The other mDNS backends of shairport-sync register only 1 service. Thus this mode changes the responder. mdnsd and its NSEC patch stay for Player mode.
- shairport-sync has no remote control for AirPlay 2 (`AIRPLAY2.md`). Thus the keys cannot control the sender, and the player cannot move the slider of the sender. The 2 volumes stay separate, as on a speaker with its own knob.

### RTP receiver

Boot mode `rtp`: `discrtp` (C, `src/discrtp`) is a sink for the PipeWire module `module-rtp-session`.

- **mDNS:** discrtp publishes 1 `_pipewire-audio._udp` service for each rate through avahi-daemon (libavahi-client). TXT: `subtype=audio format=S24BE rate=R channels=2`. The ctrl and data UDP ports are 46100 and 46101 for 44.1 kHz. Each subsequent rate uses the subsequent 2 ports.
- **Handshake:** discrtp answers the AppleMIDI handshake of the PC: IN → OK on the ctrl and data ports, CK0 → CK1, BY.
- **Jitter buffer:** L24 RTP goes into a jitter buffer, at the position of its RTP timestamp. Silence fills gaps up to the target. Larger jumps rebase the buffer. discrtp drops late packets.
- **Output:** ALSA `disc` (→ EQ → DAC) or `disc_spdif24`, S32_LE, 10 ms periods in a 40 ms buffer.
- **Clock:** a PI loop sets a slip rate (±500 ppm). Its input is the peak of buffer + ALSA delay in each second (EMA 10 s, 10 ms dead band). Each time the slip adds up to 1 frame, discrtp drops or repeats 1 frame.
- **Threads:** UDP receive (SCHED_FIFO 30), audio (SCHED_FIFO 40), control socket `/run/discrtp.sock` (`status`, `hold`, `resume`).
- **discsys:** discrtp reports state changes to discsys (`rtp report …`). discsys (`rtp.c`) changes them into `!rtp` events. discsys sends `hold` or `resume` for the play key, a headphone unplug and the sleep timer.
- MPD sleeps. Wi-Fi is always on, and Bluetooth is off.
- discrtp accepts only senders in the Wi-Fi subnet.

Reasons:

- On the PC, only a config drop-in is necessary for rtp-session. Its handshake makes sure that the player never sends data that the PC did not ask for. Thus the firewall of the PC does not have to open ports.
- PipeWire never sends IN again. Thus the player sends its OK again, up to 5 times.
- After a restart, discrtp adopts a stream that already plays on a data port.
- Frame slip keeps the code simple. A trim of the I2S clock can keep the output bit-perfect, but discfw does not do this yet.

### Display engine

- discsys stops the scan-out of the DPU after the panel goes to sleep. It starts the scan-out again before the panel wakes.
- To do this, discsys reads `/sys/class/graphics/fb0/device/debug/test_fb_disable` or `test_fb_enable`.
- `/run/dpu.stopped` shows that the scan-out is stopped.

Reason: the current is 3.0 mA lower while playback is paused, and 4.4 mA lower during playback. Do not use FBIOBLANK: POWERDOWN keeps the panel dark until the subsequent restart.

### Reboot

`/sbin/reboot` is a wrapper. On the stock kernel, it runs `discreset`, which resets the player with the watchdog. On Linux 7.4, the normal restart works.

Reason: the restart path of the stock kernel does not complete.

`discflash` holds `/run/discflash.lock` while it writes. `discreset` (also from the PC scripts and the flasher app), `reboot` and `poweroff` wait until the write ends, for a maximum of 10 minutes.

### Update over Wi-Fi

`discsys` (`ota.c`) runs the helper `/usr/libexec/discfw/ota` (`src/ota/ota`), which reads `/usr/share/discfw/ota.conf`:

1. `ota fetch CHANNEL` reads `ota.txt` from `releases/latest/download/` (stable) or `releases/download/nightly/` (nightly). `discsys` compares it with `/etc/discfw-release`.
2. `ota download CHANNEL SHA256` reads `ota.txt` again and stops if the release changed. It downloads the image to `boot/ota.part`, checks the size, the SHA-256, the files that an update needs and line 1 of `/etc/discfw-release`. Then it writes the marker `boot/ota` (`sha256`, `release`, `tries`), renames the image to `boot/rootfs.sqfs` and sets `boot/try`. `discsys` restarts the player.
3. `/linuxrc` sees the marker and arms the watchdog for 300 s (`discreset --arm 300`). Then it boots the trial copy.
4. `S99ota` runs `ota boot`. On the trial copy, `ota finish` waits for the first frame of discui and then for 30 s with no crash and no restart of `discsys` or `discui`. Then it disarms the watchdog, checks the battery, sets `boot/try` again (a power cut during the write boots the trial copy again) and runs `discflash` (3 tries). Then it restarts the player.
5. On the NAND boot, `ota nand-result` compares `/etc/discfw-release` with the marker and writes `/usr/data/discfw/ota.result`. `discsys` shows the result once.

If `/linuxrc` cannot boot the trial copy, it writes the failed step to the kernel log (`linuxrc: booting the NAND image: … failed`). If `boot/try` is still there on the NAND boot, the trial copy was not started: `ota nand-result` saves `dmesg` to `/usr/data/discfw/ota.log` and restarts the player once to try again. On a failed update, `ota.log` holds the kernel log of the NAND boot.

`boot/.lock` makes sure that only one helper runs. `disc-tryboot` and the flasher app refuse to start while the helper or `discflash` runs, and remove the OTA files.

To test against a server on the PC, put its URL in `/run/ota.url` on the player, for example `http://192.168.1.10:8000`. The helper then accepts HTTP. The URL needs the paths `latest/download/` and `download/nightly/`.

### Boot

The start scripts run in this sequence:

| Script | What it does |
|---|---|
| `S01splash` | keeps the logo on the screen and adds a progress bar |
| `S10mdev` | processes device events, for example a microSD card that you put in |
| `S11modules` | mounts FiiO's recovery system (`mtd4`) read-only at `/fiio`. Checks FiiO's kernel modules by SHA-256 and loads them (stock kernel only). |
| `S13data` | mounts the data partition (`mtd7`) at `/usr/data` and sets the clock. Selects the mode for this boot: Player, USB storage, USB DAC, Bluetooth receiver, AirPlay or RTP. |
| `S14usbgadget` | sets up what a PC sees on USB: a serial port for the shell. In USB storage mode, also the microSD card. In USB DAC mode, only a sound card. |
| `S15mainline` | only in a `make MAINLINE=1` image, and only on Linux 7.4: see [MAINLINE.md](MAINLINE.md) |
| `S20sdcard` | mounts the microSD card read-only at `/media/sd` |
| `S30dbus-daemon` | starts the system message bus (D-Bus) |
| `S35radio` | loads the Wi-Fi and Bluetooth driver and firmware from `/fiio` (Linux 7.4: its own modules, FiiO's firmware). Starts Wi-Fi if it is on, and Bluetooth if it is on. |
| `S40bluetoothd` | starts BlueZ, the Bluetooth service |
| `S50dropbear` | if SSH is on, starts it |
| `S95audio` | sets the audio paths in the SoC (stock kernel only) |
| `S99ota` | completes an update over Wi-Fi ([Update over Wi-Fi](#update-over-wi-fi)) |

Then init starts the services in `/etc/inittab`:

| Service | What it does |
|---|---|
| `discd` | controls the internal DAC, the charger, the battery gauge and the headphone jacks |
| `discsys` | system policy: buttons, screen, power, settings, Wi-Fi, Bluetooth, volume, audio output |
| `mpd-run` | runs MPD, the music player (Player mode only) |
| `mode-run` | in USB DAC, Bluetooth receiver, AirPlay and RTP modes: plays the sound from the PC, phone or Mac |
| `discui` | the UI |
| `guard` | looks for crashes and flash read errors, and saves the clock every 10 minutes |
| `getty` | a root shell on the USB serial port and on the UART |

At power-off, the start scripts stop in the opposite sequence. MPD saves the playback position, and the internal DAC powers down. Then the data partition is unmounted.

### While it plays

```mermaid
%%{init: {"flowchart": {"wrappingWidth": 320}}}%%
flowchart TD
    buttons(["Buttons"]) --> discsys
    touch(["Touch screen"]) --> discui
    discui <-- "keys, settings, state" --> discsys
    discui -- "MPD protocol" --> mpd["MPD"]
    sd[("microSD card")] -- "music" --> mpd
    discsys -- "volume, power" --> discd
    mpd -- "sample rate, mute<br/>(libdisc_hook)" --> discd
    discd -- "ioctl, I2C" --> drivers["FiiO kernel drivers"]
    drivers --> dac["2× CS43131 DAC"]
    mpd -- "PCM over I2S" --> dac
    dac --> phones(["Headphones"])
    mpd -- "bluealsa" --> bt(["Bluetooth headphones"])
```

- **MPD** plays the music. `libdisc_hook` in its ALSA output tells `discd` the sample rate and the time to mute.
- **discd** controls the internal DAC and the charger through FiiO's kernel drivers.
- **discsys** is the system policy: buttons, screen, power profiles, settings, Wi-Fi, Bluetooth, volume.
- **discui** is the UI. It draws on `/dev/fb0` and communicates with MPD and discsys.
- discfw keeps the settings and the state in `/usr/data/discfw` on the stock data partition (`mtd7`). The music is on the microSD card.
- discfw uses the stock kernel. Thus discfw must have 4 FiiO kernel modules and the radio firmware. It loads them at boot from the recovery partition of the player. Refer to [Blobs and stock firmware](../README.md#blobs-and-stock-firmware).

### Supervision

- inittab starts these services with `respawn`: `discd`, `discsys`, `mpd-run`, `mode-run`, `discui`, `guard`.
- `mode-run` runs the bridges for USB DAC, Bluetooth receiver, AirPlay and RTP modes. In AirPlay and RTP modes, it also starts avahi-daemon under `respawn`. In AirPlay mode, it also starts nqptp under `respawn`.
- The `respawn` helper starts a daemon again 2 s after it exits. The init scripts start these daemons under it: `dbus-daemon`, `bluetoothd`, `wpa_supplicant`, `wpa_cli`, `udhcpc`, `dropbear`. bluealsa has its own restart loop.
- When bluetoothd restarts, discsys reconnects the Bluetooth headphones that were connected before.
- discsys sends a ping to the UI every 5 s. If the UI does not answer 3 times, discsys kills it. If the UI crashes 2 times in 10 s, it starts in safe mode.
- If 3 crashes, restarts or squashfs errors occur in 10 s, `guard` drops the page cache. It saves the log of the first such burst in a boot to `crash.log`.
- `mpd-run` counts as a crash only an exit by a signal other than HUP, INT or TERM. After 3 crashes in 1 minute, it moves the database to `database.bad`.

Reason: a daemon that crashes restarts automatically and gets its state again from MPD, discd and sysfs. Unlike the stock firmware, nothing restarts the full stack.

### Equalizer

- The ALSA `extplug` `disc_eq` (`libasound_module_pcm_disc_eq.so`) is in front of each output: `disc` → `disc_dac` (the hooks PCM), `disc_spdif` → `disc_spdif_hw`, `disc_bt` → `bluealsa`, `disc_usb` → `disc_usb_hw` (sound card `DiscUSB`).
- discsys finds the preset for each output and writes it to `/run/eq.dac`, `eq.spdif`, `eq.bt`, `eq.usb`. The plugin does a check of the file 20 times for each second of audio. It applies changes immediately.
- Both jacks use the same `disc` PCM. Thus `/run/eq.dac` gets `eq.jack35` or `eq.jack44`, for the active jack in discsys:
  - discsys finds the active jack in `hw.c` (`jack_update`) from the `!jack` and `status` messages of discd. It saves it as the state `audio.jack`.
  - With `--fake-hw`, use `discfw jack plug|unplug 35|44`.
  - If a settings file has the old `eq.dac`, discsys loads its value into both jack keys.
- The core is in libdisc (`eq.c`): parser, RBJ biquads in double precision, auto preamp, DSP.
- The format and the channels do not change (S16, S24, S24_3, S32). With no filters and a 0 dB preamp, the output is a bit-exact copy.
- If the filter count stays the same, the plugin changes the coefficients and keeps the filter state. If not, it fades out and in over 5 ms.
- After each block, the plugin sets very small filter state values to zero. This is because MIPS traps denormals into slow kernel emulation.

Reason: the equalizer operates for MPD, `discuac` and Bluetooth without a patch for MPD.

### Radios

- `S35radio` loads `bcmdhd` with stock parameters at each boot. `bcmdhd` also controls the Bluetooth power line, and it must have a 1 MB contiguous buffer. For these 2 reasons, `S35radio` loads it early and never unloads it. The chip stays off until you turn on Wi-Fi or Bluetooth. Wi-Fi and Bluetooth start in parallel.
- Wi-Fi uses wpa_supplicant and udhcpc. `wpa_cli` runs `wifi-event`. When the network changes, `wifi-event` gets a new lease. This is necessary because udhcpc alone keeps the old lease until renewal.
- Bluetooth uses `brcm_patchram_plus` on `ttyS0`, bluetoothd and bluez-alsa:
  - `brcm_patchram_plus` sends the patch at 3 Mbaud. `hci0` is ready after 0.7 s.
  - If `hci0` is not there after 3 s, `S35radio` does a power cycle and uses the stock 115200 baud. Then `hci0` is ready after 4.9 s.
  - bluez-alsa is an A2DP source. In Bluetooth receiver mode, it is an A2DP sink.
  - `bt.autoreconnect=0` runs bluetoothd on a copy of `main.conf` with `ReconnectAttempts = 0`. It also skips the auto-connect at `bt on`.
- The bluez-alsa codecs are SBC and AAC (fdk-aac) by default, plus `-c aptx -c aptx-hd -c ldac -c opus`. LDAC comes from `package/libldac` as a float build, because the fixed-point build uses more CPU. Settings give these flags: `--sbc-quality` from `bt.sbc_quality`, `--ldac-quality` and `--ldac-abr` from `bt.ldac_quality`. With `bt.battery`, bluez-alsa also runs HFP-AG for the battery level of the headphones.
- Codec selection: discsys monitors the PCMs of bluez-alsa over D-Bus.
  - `GetCodecs` lists the codecs that the Bluetooth headphones support. discsys asks again 0.5 s after BlueZ adds or removes an endpoint of the headphones. This can occur after the PCM appears, if the headphones connected first.
  - If the codec of the headphones is not the selected codec, discsys calls `PCM1.SelectCodec`. It pauses MPD during the change.
  - bluez-alsa builds the transport again. Thus the PCM disappears and appears again.
- After a PCM appears, discsys waits 2 s before `SelectCodec`. If `SelectCodec` fails, discsys tries again one time. A `SelectCodec` before the 2 s cancels the AVDTP Open of BlueZ. This caused bluetoothd 5.79 to crash.
- Headphone buttons: discsys registers with BlueZ as a media player (`Media1.RegisterPlayer`). Thus `uinput` is not necessary.
- Track metadata: discsys publishes the `Metadata` property (MPRIS format: `xesam:title`, `xesam:artist`, `xesam:album`, `xesam:trackNumber`, `mpris:length`) of the registered player, and the `Position` (int64 µs) at each MPD player event. Tags are trimmed to valid UTF-8 after the `snprintf` truncation, because a string cut in the middle of a character makes BlueZ reject the whole property. BlueZ sends the metadata to each connected AVRCP controller, for example a car head unit. `mpdc_refresh` reads `currentsong` when the song id changes and emits the property then, and the `Position` right after the `Metadata` (each `Metadata` parse resets the BlueZ position to 0, so the `Position` must come after it). The `Position` is skipped when the track has no known duration, because BlueZ then keeps a duration of 0 or of the previous track and a position would send a spurious track-end. The initial `Metadata` and `Position` go into `RegisterPlayer`, so a car that connects while a song plays gets both at once. The QUEUE events of MPD also trigger the refresh: with the player stopped, an empty queue emits an empty `Metadata`, which makes BlueZ send a track change and clear the display.

### Long lists

- Songs, Recently added and Hi-res read the database file of MPD with `mpddb.c`. The file is `mpd/database`: simple plugin, uncompressed, format 2. With 54,501 songs, this takes 0.55 s. The MPD protocol takes approximately 15 s. If the file is not there, discui uses `find` in pages of 1000. This is because MPD disconnects a client whose reply is more than 8 MiB.
- Recently added keeps the newest 2,000 songs in a min-heap on `added`. Hi-res filters by `Format`. Shuffle all is a single `add ""`.
- The Queue and playlist screens read ranges of 100 songs when necessary. `pager.c` uses `playlistinfo` or `listplaylistinfo` with a range. Sort loads the full list in ranges of 1000. Save as playlist uses the `save` command of MPD.
- Do not use the `sort` command of MPD. It copies each match before it applies the window. With 54k songs, the kernel OOM-killed MPD. This occurred again at each restart while the view stayed open.

## Test without flashing

For all these methods, the player must run discfw and be connected over USB.

- **USB shell:** `scripts/disc-sh 'cmd' ...` runs commands. `scripts/disc-sh --push LOCAL /tmp/FILE` copies a file at approximately 16 MB/s and checks its SHA-256. The device is `/dev/serial/by-id/usb-discfw_discfw_Serial_discfw-if00`. To change it, set `DISC_TTY`. Your user must have access to serial ports, often through the `dialout` or `uucp` group.
- **Single files:** run `make br-<pkg>-rebuild`, then `scripts/disc-hotpatch usr/bin/mpd usr/sbin/discd ...`. The script copies each file from `output/target` into RAM and bind-mounts it over the original. It mounts a file only when its SHA-256 on the player is correct, and tries a failed copy 3 times. Then restart the daemon with `killall discd discsys discui mpd`. Init starts the daemons again. A restart of the player removes the change.
- **Full image in the current system:** run `make && scripts/disc-tryimage`. The script copies `rootfs.squashfs` into RAM and mounts it. It binds its `/bin /sbin /lib /usr /etc /var` over the current directories and restarts the services. A restart of the player removes the change.
- **Boot an image one time:** run `make && scripts/disc-tryboot`. The script stores `rootfs.squashfs` in `/usr/data/discfw/boot`, sets a one-time flag and restarts the player. `/linuxrc` loop-mounts the image. After that, the player boots the NAND image again.
- **Write the NAND from discfw:** run `make flash-update`.
  - The flasher app does a trial boot as above. Then `discflash` on the player writes only the `mtd2` blocks that are different.
  - `discflash` reads back all these blocks through `/dev/mtdblock_bbt_ro2`, the boot path of the kernel. If they are correct, it deletes the trial copy.
  - If `mtd2` is mounted (after a NAND boot), `discflash` does not write.
  - Blocks after the end of the image keep their old data. Squashfs never reads them.
  - `discflash -n FILE` counts the blocks that are different and writes nothing. `discflash -b` lists the bad blocks of `mtd2` as the kernel sees them. `discflash -p PROGRESS FILE` also writes its progress to the file `PROGRESS` after each block: the pass (`write` or `check`), the number of blocks done, and one character per block (`.` not done, `u` unchanged, `w` written).
  - For the first installation, for the stock firmware, and if the player does not boot, use `discfw-flasher install` or `discfw-flasher restore-stock` in mask-ROM mode.
- **Check the NAND:** `scripts/disc-verify [SQUASHFS]` reads back `mtd2` and compares each 128 KiB block with the image (default `output/images/rootfs.squashfs`). `NODROP=1` does a check of the data that is already in the page cache.
- **Screenshot:** `scripts/disc-shot FILE.png`.
- **Boot timeline:** `/run/boot.log` lists the start and the end of each init script, in seconds after the kernel starts. It also lists the first frame of discui.
- **USB modes:** a mode change restarts the player. Thus do the tests of these modes from a trial boot. Before each mode change, set the trial boot again: run `touch /usr/data/discfw/boot/try`, then `discfw mode storage|usbdac|btrx|airplay|rtp|player`. USB DAC mode has no serial shell, so use SSH.

## PC build

`scripts/host-build [test|test-asan|discsys|discrtp|discui|all]` builds into `output/host-discfw`. `HOST_OUT_NAME` changes the folder name. The targets are:

- `test`:
  - libdisc and its unit tests, which run at each call.
  - The discrtp unit tests: AppleMIDI layouts, sessions, and the jitter buffer with simulated clock drift, Wi-Fi bursts and loss.
  - The discui unit tests (`src/discui/test`).
- `test-asan`: the libdisc unit tests with ASan and UBSan.
- `discsys`: `discsys` with ASan and UBSan. `DISC_FAKE_HW=1` (or `--fake-hw`) runs it without the hardware of the player.
- `discrtp`: `discrtp` with ASan and UBSan, and the test tools `test/rtpsend` and `test/rtpcmp`:
  - `discrtp` options: `--host` (no Wi-Fi checks, null output), `--out file:PATH`, `--no-mdns`, `--port-base N`.
  - `test/rtpsend` operates as the PipeWire side: the handshake, then a known 24-bit pattern. Options: `--ppm`, `--loss`, `--burst`.
  - `test/rtpcmp` compares a file output with that pattern, bit for bit.
- `discui`: a headless `discui --host` (or `DISCUI_HOST=1`) with ASan and UBSan. It draws into memory. Control it through its debug socket. `shot` saves screenshots.
- `all`: all the targets above, plus `discd` and `discctl`.

Environment variables:

- `DISC_RUN_DIR`: sockets. The default is `/run`.
- `DISC_DATA_DIR`: settings and state. The default is `/usr/data/discfw`.
- `DISC_MUSIC_ROOT`
- `DISCUI_FONT`
- `DISCUI_ROTATE=0`: no 180° rotation.
- `DISC_MINUTE_MS`: with fake hardware, the length of 1 minute for the Wi-Fi and Bluetooth idle-off and the sleep timer.

To do tests with real music, point these variables to an MPD on the PC. To start a mode with a fake source:

- `echo btrx > $DISC_RUN_DIR/discfw.mode` starts discsys and discui in Bluetooth receiver mode, with a fake phone.
- `echo airplay` starts AirPlay mode with a fake source (`discfw airplay fake start|stop|remote 0|1|meta …`).
- `echo rtp` starts RTP mode (`discfw rtp fake start [PEER] [RATE]|stop`, or a real `discrtp --host`).

`scripts/host-foldertest` does an end-to-end test of folder playback. It makes a small music tree and runs MPD on the PC (null output) and the headless UI. It taps rows, uses menus and does a check of the queue:

- the start track and rejected files
- play through folders and the end of the microSD card
- the recursive order, shuffle and CUE sheets
- the Library menus of Songs, Hi-res and Recently added
- the sequence of a playlist made from a folder

You must also have mpd, mpc, socat and ffmpeg. Run the script after each change to folder playback or library playback.

`scripts/host-outputtest` does a test of output routing. It uses an MPD on the PC with null outputs that have the same names as on the player (DAC, BT, USB). It also uses `discsys --fake-hw` (`discfw usb attach [hw] | detach`, `discfw bt connect | disconnect`). It does a check of:

- the priority
- the pause or the resume after the loss of a USB or Bluetooth output
- MPD fixed at 100 with hardware volume
- the software volume for each device
- an output that MPD restored, but that does not exist now

You must also have mpd, mpc and ffmpeg. Run the script after each change to routing or volume.

`scripts/host-airplaytest [SHOTDIR]` does a test of AirPlay mode with `discsys --fake-hw` and the headless UI. It does a check of:

- the Wi-Fi check before the mode
- the volume of the player, which the sender does not change
- `!airplay` events
- the keys, with and without remote control
- the sleep timer
- the screens while it waits and while it plays (screenshots into SHOTDIR)

Then it does a test of the D-Bus path against a stand-in for shairport-sync on a private bus, also with a restart of the stand-in. `DISC_AIRPLAY_DBUS=1` makes `--fake-hw` use D-Bus for AirPlay. You must also have socat, dbus-daemon, gdbus and python3-gi.

`scripts/host-rtptest [SHOTDIR]` does a test of RTP mode in the same way:

- First, with a fake stream: the Wi-Fi check, `vol.rtp`, `!rtp` events and the play key. Also the hold at a headphone unplug and at the sleep timer, and the screens.
- Then, with the real `discrtp --host`, and `rtpsend` as the sender: bit-exact output at 48 and 44.1 kHz, and reports to discsys. Also hold and resume through discrtp, and a restart of discrtp during a stream.

You must also have socat.

`scripts/host-lyricstest [SHOT_DIR]` does an end-to-end test of lyrics in the same way:

- It makes files with lyrics in all tag formats: ID3 USLT, SYLT and TXXX, Vorbis, Opus, MP4, ASF, Matroska, APE, Lyrics3, WAV and AIFF chunks.
- It makes sidecar files in old encodings: KOI8-R, CP866, CP1251, UTF-16, GBK, Shift-JIS, RTF and HTML documents, a CUE image.
- Then it taps, swipes and holds in the overlay for the cover and the lyrics.

You must also have python3-mutagen. `--fixtures DIR` only writes the files, and it writes small files for the player. `make -C src/common test/lyricsdump` builds a tool for the PC. The tool runs the lookup on files, or on `path\ttitle\tartist\talbumartist\ttrack\talbum` lines from stdin. It prints the source, the encoding and the time for each file.

The PC build must have:

- a C compiler with ASan and UBSan
- make, cmake, ninja, pkg-config, rsync, curl
- the development packages of glib-2.0 (with gio-unix), libmpdclient ≥ 2.23, libpng, libjpeg and zlib

If `dl/lvgl` does not have the LVGL source, the build downloads it and checks it against `package/lvgl/lvgl.hash`.

### PC tests

`scripts/host-test [--container] [all|unit|shell|ui|crawl|monkey] [--full] [-- PYTEST_ARGS]` runs all the tests. GitHub Actions runs the same tests on each push and pull request (`.github/workflows/test.yml`), with the tests of the flasher app (`cargo test` and `make -C writer test` in `flasher-app/`). The long crawl and monkey runs occur each night.

- `--container` runs in `docker/hosttest.Dockerfile` with podman or docker. The image has Ubuntu 24.04 with libmpdclient 2.23, and MPD 0.24.8 with the patches of the player. Thus the CUE checks pass. Its objects go to `output/host-ctr`.
- `unit`: `host-build test` and `test-asan`.
- `shell`: the 5 `host-*test` scripts above.
- `ui`: the pytest suite in `test/`.
  - It does a test of each screen, menu, settings page and mode.
  - It runs against an MPD on the PC with null outputs, `discsys --fake-hw` and the headless UI. Each test gets a new stack.
  - A test also fails if it finds a sanitizer report, an LVGL or GLib warning in a log, or an unexpected exit. It also fails if a process does not exit correctly on SIGTERM.
  - The PC builds link a sanitized libdisc.
  - You must have python3-pytest, ffmpeg and the fonts that the Dockerfile names. For 4 parallel workers, you must also have python3-pytest-xdist.
- `crawl`: from the home screen, each screen and each settings page, the crawler taps and holds the rows and buttons that it finds. In long lists, it uses a sample. It records each state that it gets to. It skips actions that stop the session or delete data (`DENY` in `test/harness/crawl.py`). `test_destructive.py` does the tests of these actions. The crawler resets the screen-timer and power settings that it changes.
- `monkey`: random taps, holds, swipes and rotations from a seed (`--seed N`, `MONKEY_SEED`) for 60 s. With `--full`: 4 seeds × 5 min.
- `--full`: the nightly run, with a deeper crawl and a longer monkey run.

The results go to `output/host-test`:

- `summary.md` and JUnit files.
- For each test, `artifacts/<test>/` with the process logs and a screenshot of each state that the test got to. If the test fails, also the UI tree (`dump.txt`) and `state.txt`.
- `index.html` shows all screenshots.
- `crawl.json` lists states, edges, and taps that changed nothing.

The tests control the UI through its debug socket (`discfw ui`, `src/discui/dbg.c`). In addition to `tap`, `swipe` and `shot`, the socket has these commands:

- `idle`: waits until the input and the scroll movement stop.
- `rows`: lists the rows of the current list from its model.
- `row N tap|hold`: scrolls a row into view and taps or holds it.
- `tapt` and `holdt TEXT`: find a row or a visible label by its text.
- `targets`: lists the items that you can tap or hold.
- `at X Y`: tells which item a tap at that position touches.
- `type TEXT`: fills a text prompt.
- `state`: reports the screen stack, the settings page, the list, the modal and the toast.

`discfw schema [PREFIX]` lists each setting with its type, page, label, range, choices, default and value.

## Tests on the player

The test scripts are in `/usr/libexec/discfw-test/` on the player. Their source is in `scripts/device/`. Run them through `scripts/disc-sh` or SSH.

| Script | Tests |
|---|---|
| `skipstress.sh` | random bursts of next and previous. Checks the DMA pace, the MPD time and the DAC state. |
| `skiplat.sh` | skip latency |
| `ratetest.sh DIR` | each file in DIR: PCM rate, DMA pace, `SP_SRATE` on both chips |
| `transport.sh DIR` | gapless, seek, pause, stop |
| `soak.sh SECONDS` | long playback |
| `loadtest.sh FILE` | playback with CPU, microSD and memory load |
| `radiotest.sh` | the start of Wi-Fi and Bluetooth, as the stock firmware does it |
| `uitest.sh [DIR]` | discsys, discui and MPD through their sockets. Plays DIR, then pauses. |
| `lyricstest.sh LIST [OUT]` | plays each URI in LIST and prints the lyrics that discui found: lines, synced, source, encoding, lookup ms. Changes the queue. |
| `hwprobe.sh` | read-only hardware overview |
| `msctest.sh` | USB mass storage together with the serial port, from a RAM disk. Run it detached. It removes its changes automatically. |
| `dretest.sh` | DRE, on both kernels. Turns DRE on and off, during a stream and after a power-down, and reads its registers from the 2 DACs. Disconnect headphones first. |
| `filtertest.sh` | DAC filters, on both kernels. Sets each filter, plays silence and reads the filter register of the 2 DACs. Disconnect headphones first. |
| `spdiftest.sh [SECONDS] [RATE...]` | S/PDIF output, on both kernels. Plays a quiet tone at each rate. Checks the DMA pace, the clock, the transmitter and that the DACs stay off. Disconnect headphones first. |
| `usbdactest.sh [URI]` | the external USB DAC, over SSH. Asks you to connect and disconnect the DAC. Checks the role, the 5 V, the sound card, the routing, the rate, the volume, the pause on loss and the battery current. |
| `airplaytest.sh` | AirPlay receiver mode over SSH, with a Mac: services, ports, session, PCM rate and pace, volumes, battery current |
| `rtptest.sh [SOAK_MIN]` | RTP receiver mode over SSH, with a Linux PC: services, UDP ports, stream, PCM rate and pace, hold and resume, battery current. With SOAK_MIN, it also shows the counters of the receiver every minute and checks that no underruns occur. |

## Measurements

The rows for skip, memory and stability are from 2026-11-25, before the current UI and discsys. It is necessary to measure them again.

| What | Result |
|---|---|
| Skip at the same sample rate (from `mpc next` until the PCM runs again, ~10 ms resolution) | 29–49 ms |
| Skip with a rate change | approximately 300 ms |
| Services ready after the kernel start (2026-12-02, NAND boot, `/run/boot.log`) | 4.3 s (before: 9.8 s). `rcS` 1.25 s, of which the microSD card mount is 0.5 s. |
| First UI frame after the kernel start (same) | 4.6 s (before: approximately 12.8 s, because the UI waited for the MPD database) |
| Bluetooth ready and bluealsa started (same) | 5.8 s (before: 19.3 s). `hci0` 0.7 s after `brcm_patchram_plus` starts (before: 8.7 s). |
| Restart until USB is available again | approximately 7 s |
| `S95audio stop` | 0.35 s |
| Memory use (RSS) | mpd 12.6 MB, bluetoothd 2.9 MB, discui 2.6 MB, dbus 1.1 MB, discd 0.4 MB |
| MPD memory with a 54,501-song database and a 16k queue (2026-11-28) | 33–35 MB RSS |
| Equalizer CPU (2026-11-27) | 10 filters: 2.1 % at 44.1 kHz, 18 % at 384 kHz. 30 filters: 4.9 % and 44 %. |
| Bluetooth encoder, 48 kHz stereo, % of 1 core (2026-11-29) | LDAC 990 kbps 3.0 (fixed point 3.7), aptX HD 8.3, AAC 220 kbps 4.2 |
| USB update (the `disc-update` script, before the flasher app), 20.6 MB image (2026-11-29) | 155 of 158 blocks written and checked in 8.4 s. Unchanged image: 2.0 s. Copy into `/usr/data`: 1.6 MB/s. Full run: 55–103 s. |
| Stability | rates 20 of 20, transport 8 of 8, skip bursts 60 of 60, load test without errors, no pops at start, stop, skip or power-off |

## Roadmap

- **USB DAC mode:** native DSD (alt setting 2 of the gadget) and DoP.
- **AirPlay receiver:** a test with an iPhone, the battery current during playback, dropouts with Wi-Fi power save on.
- **RTP receiver:** conceal lost packets. At this time, each lost packet plays 4.3 ms of silence, which you hear as a click. Bit-perfect output through a trim of the I2S clock, instead of frame slip.
- **Bluetooth receiver:** tests with phones: pairing, and volume in both directions. BlueZ 5.79 offers volume notifications to the phone only if the phone, as a controller, does not support absolute volume (`avrcp.c` `target_init`). Also delay reporting and LDAC decoding.
- **Power:** measure the radio idle-off on the player.
- **Ideas that the open user space makes possible:** more MPD plugins.
- **Mainline kernel:** [MAINLINE.md](MAINLINE.md).
