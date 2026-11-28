# erhai-distro

Ubuntu Desktop 26.04 LTS (GNOME) for the OnePlus Pad 3 (OPD2415, codename
"erhai", Snapdragon 8 Elite SM8750), running on a mainline Linux kernel
kept in the separate `erhai-linux` repository. Android itself is not
touched: only the boot partitions (the kernel) and `userdata` are
replaced, and flashing the stock boot images back and formatting
`userdata` brings Android back.

This repository contains the build scripts, the initramfs, the Ubuntu
packages that add hardware support, and the system configuration. It
contains no proprietary files: the firmware and the stock device tree are
taken at build time from copies of your own tablet's partitions, made while
it still runs Android (see Building).

## Hardware support

| Component | Support |
|---|---|
| Display | 3392x2400 panel with backlight control |
| GPU | Adreno 830: OpenGL 4.6, OpenGL ES 3.2, Vulkan 1.4, OpenCL 3.0 |
| Touch and pen input | yes |
| Keyboard cover | keyboard and touchpad over the pogo connector |
| Buttons | power and volume |
| Wi-Fi | 2.4, 5 and 6 GHz |
| Bluetooth | yes |
| Speakers | all six, with thermal protection |
| Microphones | internal microphones |
| USB-C | USB 3, DisplayPort video and audio out, USB audio devices |
| Battery and charging | battery level, USB PD and PPS fast charging, bypass charging from the quick settings |
| Storage | system and personal files on separate volumes, optional encryption |
| Suspend | sleep and wake with the power button and the keyboard cover |
| Sensors | screen rotation, automatic brightness, compass, gyroscope |
| Cameras | front 8 MP and rear 13 MP with autofocus |
| Flashlight | from the quick settings |
| NPU | Hexagon NPU for programs that use FastRPC (`libcdsprpc`) |
| Video | hardware decoding of H.264, H.265, VP9 and AV1, encoding of H.264 and H.265 |
| Face unlock | with the front camera |
| x86 programs | run through FEX |

## Installing

Each release comes as two packages: `install` for a new installation and
`update` for a tablet that already runs an earlier release (see System
updates). Installing uses the `install` package, with `boot.img`,
`init_boot.img`, `vendor_boot.img` and `userdata.img`.

Installing formats `userdata`, which erases all your data. The
bootloader must be unlocked. Only `userdata` and the boot partitions of the
current slot are written; firmware, bootloader and vbmeta partitions are
not touched. The current slot must be the one the partition copies for the
build were made from (see Building).

```
fastboot getvar current-slot
fastboot flash boot        boot.img
fastboot flash init_boot   init_boot.img
fastboot flash vendor_boot vendor_boot.img
fastboot flash userdata    userdata.img
fastboot reboot
```

On the first boot the tablet asks whether to encrypt the system and your
files, only your files, or nothing, and for a password. It then sets up the
storage, with the progress on the screen, and starts the GNOME setup, which
creates your account.

Do not relock the bootloader while this system is installed.

## Returning to Android

Flash the stock `boot`, `init_boot` and `vendor_boot` images of the current
slot from your copies, then erase the data with `fastboot -w`.

## Storage

The `userdata` partition holds two volumes:

| Volume | Size | Mounted on | Contents |
|---|---|---|---|
| `root` | 64 GiB | `/` | the system |
| `data` | the rest | `/data` | your files (`/home`) and the apps from the App Center and Flatpak |

| Choice at first boot | Encrypted | Password at startup |
|---|---|---|
| Encrypt everything (recommended) | `root` and `data` | yes |
| Encrypt only my files | `data` | yes |
| No encryption | nothing | no |

Encryption is LUKS2 (AES-256-XTS), done by the storage controller's inline
crypto engine. One password opens both volumes. To change it:

```
sudo cryptsetup luksChangeKey /dev/mapper/erhai-root
sudo cryptsetup luksChangeKey /dev/mapper/erhai-data
```

## System updates

Updates come through APT, from this build's own repository next to
Ubuntu's: the hardware support, the kernel and the configuration of the
tablet are packages, and a release is a new version of them. The Software
Updater shows them with Ubuntu's updates, or in a terminal:

```
sudo apt update && sudo apt full-upgrade
```

A tablet several releases behind gets the newest one in one step. Files,
settings and the programs installed with APT all stay.

The repository's packages are the tested ones: APT prefers them over
Ubuntu's (`/etc/apt/preferences.d/erhai.pref`), so an Ubuntu update of
one of them (Mesa, PipeWire, libcamera and the others in the Packages
table) does not replace them.

### Kernel updates

The kernel comes as a package too, `linux-image-7.4.0-rc2-erhaiN`, but the
tablet cannot write its own boot partitions: a new kernel starts once its
boot images are flashed from a computer with fastboot. Until then the
tablet keeps starting the kernel it has. After an update that brings a
kernel, the desktop shows a notification and APT prints a line;
`erhai-kernel` says what is installed and flashed, and gives the download
link, the checksums and the steps:

```
erhai-kernel
```

The steps are the same every time: download `erhai-boot-REL.zip`, unpack
it, check the checksums against the ones the tablet shows, start the tablet
in fastboot (`sudo systemctl reboot --reboot-argument=bootloader`) and run:

```
fastboot flash boot        boot.img
fastboot flash init_boot   init_boot.img
fastboot flash vendor_boot vendor_boot.img
fastboot reboot
```

The older kernels stay installed, so flashing the boot images of one of
them goes back to it. The running and the flashed kernel cannot be
removed. Boot images whose kernel is not installed stop at a message on
the panel and restart into fastboot, so that the boot images of an
installed kernel can be flashed.

### Setting up updates on 1.0 and 1.0.1

Releases up to 1.0.1 do not have the repository yet. Install it once,
then the release package:

```
wget https://johnthefarm3r.github.io/erhai-apt/erhai-repo.deb
sudo apt install ./erhai-repo.deb
sudo apt update && sudo apt install erhai-desktop
```

This takes over the files of the installed release without changing them,
and installs the kernel package; flash its boot images as above.

### Full system images

A release also comes as a complete system image, for a new installation
(see Installing) or to replace a system that no longer works. Its `update`
package holds the new system, `erhai-system-VERSION.zst`, and the boot
images. The system file is not a partition image: never flash it with
fastboot.

1. On the tablet, stage the new system:

   ```
   sudo erhai-update erhai-system-VERSION.zst
   ```

   It checks the file and shows the installed and the new version. A system
   older than the installed one is refused unless `--allow-downgrade` is
   given. The installed version is in `/usr/lib/erhai-release`.
2. Turn the tablet off, start it in fastboot by holding volume down and
   power, and flash the boot images of the release as above.

The new system is written on that boot. Accounts, network and Wi-Fi
networks, Bluetooth, face unlock and the other settings listed in
`initramfs/keep` are kept; more paths can be added in
`/data/system/keep.local`. Apps from the App Center and Flatpak stay.
Programs installed with APT are part of the system volume and are replaced
with it: they need to be installed again. No data is lost.

## Face unlock

Set up a face in Settings, Users, Face Unlock. It unlocks the lock screen
and answers sudo and administrator prompts. The password always works as
well, and the first login after a boot always asks for it.

The front camera has no depth sensor, so a photo of your face can unlock
the tablet.

## Troubleshooting

If the fastboot screen goes blank after `userdata` is flashed and
`fastboot reboot` gets no answer, hold the power button to restart. The
installation is complete.

If the tablet stops in fastboot after a reboot, check
`fastboot getvar slot-unbootable:a` (or `:b` for slot B). If it reports
`yes`, run `fastboot set_active a` (or `b`) and reboot.

## Building

The hardware packages (`scripts/debs.sh`) are cross compiled for arm64 by
the native toolchain, in an amd64 build root with arm64 as a foreign
architecture (`scripts/ubuntu-buildenv.sh`).

Requirements on the build machine: an aarch64 cross compiler, `mmdebstrap`,
`lvm2`, `git`, QEMU 10 or newer registered as the arm64 binfmt handler (with
the F flag), `dpkg-dev`, AOSP `mkbootimg` and `avbtool`, `img2simg`,
`mtools`, `erofs-utils`, `m4`, `alsa-utils`, `e2fsprogs`, `curl` and a
static arm64 busybox; `apt-utils`, `gnupg` and `zip` for the packages and
the APT repository. The kernel also needs a Rust toolchain on the `PATH`:
`rustc` with the `rust-src` component (for example through rustup), the
`bindgen` command line tool (`cargo install bindgen-cli`) and libclang.
`scripts/kernel.sh` stops if Rust support did not make it into the kernel
configuration.

1. While the tablet still runs Android, with root access, find its slot
   with `adb shell getprop ro.boot.slot_suffix` (`_a` or `_b`) and copy
   these partitions of that slot into `$BACKUP`: `modem`, `bluetooth`,
   `vendor_boot`, `dtbo` and `dsp`, plus `super`. For slot A:

   ```
   adb exec-out "su -c 'dd if=/dev/block/by-name/modem_a bs=4M'" > $BACKUP/modem_a.img
   ```

   Also copy `boot` and `init_boot` of the slot the same way. The build
   does not use them, but together with `vendor_boot` they are what you
   need to return to Android. Set `SLOT=b` for the build if the copies are
   from slot B.
2. Create a key for signing the boot images:
   `openssl genrsa -out $WORK/keys/avb-boot-rsa4096.pem 4096`.
3. Run, in this order:

   ```
   scripts/kernel.sh
   scripts/firmware.sh
   scripts/ubuntu-buildenv.sh
   scripts/initrd-root.sh
   scripts/debs.sh
   scripts/ubuntu-base.sh
   scripts/fex-rootfs.sh
   scripts/system-debs.sh
   scripts/ubuntu-rootfs.sh
   scripts/images.sh
   ```

The images are written to `$OUT/install`. Paths are set in
`scripts/env.sh` and can be overridden in the environment. Steps whose
inputs did not change are skipped; `ERHAI_REBUILD=1` builds everything
again.

`scripts/system-debs.sh` builds the packages of a release into
`$WORK/debs-system`: the kernel (`linux-image-REL`, with the checksums of
its boot images), `erhai-desktop` (the `overlay/` tree, at the version in
`overlay/usr/lib/erhai-release`, depending on the exact versions of the
kernel and the hardware packages), `erhai-repo` and `erhai-face-models`.
The system image is installed from these packages, so a new installation
and an updated tablet are the same.

### The APT repository

`scripts/repo.sh DIR` adds the release to the repository in `DIR` and signs
it; `DIR` is then published as it is at the address in `scripts/env.sh`
(`APT_URL`). It keeps the packages of the newest two releases. Its checks
refuse, and leave `DIR` as it was, when a package or kernel is already in
the repository with other contents, when a release lacks a package it
depends on, when a signature does not verify, or when the repository
outgrows what the hosting takes.

- The signing key is a GnuPG home in `$APT_KEY`, made once with
  `gpg --homedir $APT_KEY --quick-gen-key 'erhai APT repository' ed25519 sign never`
  and never published. Keep a copy: updates signed with another key are
  refused by every tablet.
- A package that changes needs a new version: `revision` in its
  `packages/<name>/` for the hardware packages, `VERSION` in
  `overlay/usr/lib/erhai-release` for `erhai-desktop`, `KERNEL_BUILD` in
  `scripts/env.sh` for the kernel (also when only its boot images, the
  initramfs, changed).
- The boot images are reproducible: the same inputs give the same images,
  whose checksums the kernel package carries.

## Repository layout

| Path | Contents |
|---|---|
| `scripts/` | build scripts |
| `packages/` | Ubuntu packages added or changed for the hardware |
| `overlay/` | files added to the system: audio, sensors, storage, first boot |
| `initramfs/` | early boot: storage setup, unlocking and the setup screens |
| `audio/` | sound card topology |
| `tools/` | helpers for the device tree, firmware and camera tuning |

### Packages

| Package | Change |
|---|---|
| erhai-desktop | the tablet's configuration and the exact versions of one release |
| linux-image-REL | the kernel and its modules, with the checksums of its boot images |
| erhai-repo | the APT repository of this build and its signing key |
| erhai-face-models | the face unlock models |
| mesa | newer release with Adreno 830 support (OpenGL ES, Vulkan, OpenCL) |
| libdrm | newer release, needed by that Mesa |
| wayland-protocols | newer release, needed by that Mesa |
| fastrpc | library for running code on the DSPs |
| libssc | client library for the Qualcomm sensor core |
| iio-sensor-proxy | sensor core support |
| hexagonrpcd | reads the tablet's sensor configuration |
| qbootctl | marks the boot slot as successful |
| libcamera | autofocus and support for both camera sensors |
| pipewire | built against the newer libcamera |
| gnome-control-center | Face Unlock settings |
| gnome-settings-daemon | smoother automatic brightness |
| erhai-speakers | speaker thermal protection |
| erhai-motion | gyroscope and accelerometer as an input device |
