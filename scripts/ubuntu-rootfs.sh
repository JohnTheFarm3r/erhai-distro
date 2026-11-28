#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Stage the Ubuntu root filesystem in $WORK/ubuntu-stage from the base system
# (scripts/ubuntu-base.sh): the tablet's firmware ($FWROOT, scripts/firmware.sh)
# and the packages of the release (scripts/system-debs.sh): erhai-desktop with
# the overlay/ tree of this repository, the kernel and the hardware packages,
# the same ones the APT repository holds (scripts/repo.sh). There is no user
# account: GNOME's first run setup creates it on the tablet. Writes only to
# $WORK.
set -eu
. "$(dirname "$0")/env.sh"
S=$WORK/ubuntu-stage
ch() { sudo chroot "$S" "$@"; }
R=$WORK/debs-system
[ -s "$R/release.list" ] || { echo "ubuntu-rootfs.sh: no release in $R: run scripts/system-debs.sh" >&2; exit 1; }

sudo rm -rf "$S"; sudo mkdir -p "$S"
sudo cp -a "$WORK/ubuntu-base"/. "$S"/

# Firmware and sensor configuration from the tablet's own partitions.
sudo cp -a --no-preserve=ownership "$FWROOT"/lib/firmware/. "$S"/usr/lib/firmware/
sudo cp -a --no-preserve=ownership "$FWROOT"/usr/. "$S"/usr/
sudo mkdir -p "$S/var/lib"
sudo cp -a --no-preserve=ownership "$FWROOT"/var/. "$S"/var/

# The release, installed from a local repository so APT knows its packages.
# erhai-repo goes first: it lets this build's kernel past the base system's
# pin against kernels, and its source, the published repository, stays off
# while the image is built, so every package comes from this build.
L=/var/cache/erhai-debs
sudo rm -rf "$S$L"; sudo mkdir -p "$S$L"
(cd "$R" && sudo cp $(cat release.list) "$S$L/")
(cd "$S$L" && dpkg-scanpackages -m . /dev/null | sudo tee Packages >/dev/null)
echo "deb [trusted=yes] file:$L ./" | sudo tee "$S/etc/apt/sources.list.d/erhai-local.list" >/dev/null
sudo mount --bind /proc "$S/proc"; sudo mount --bind /dev "$S/dev"
trap 'sudo umount "$S/dev" "$S/proc" 2>/dev/null || :' EXIT
sudo cp /etc/resolv.conf "$S/etc/resolv.conf.erhai"
ch sh -c 'mv /etc/resolv.conf /etc/resolv.conf.orig 2>/dev/null; cp /etc/resolv.conf.erhai /etc/resolv.conf'
# APT's update and dpkg hooks (update notifier, command-not-found,
# AppStream) only refresh caches the running system refreshes itself,
# and take minutes in the build. Skip them while building.
printf '#clear APT::Update::Post-Invoke-Success;\n#clear DPkg::Post-Invoke;\n' |
	sudo tee "$S/etc/apt/apt.conf.d/zz-erhai-build" >/dev/null
ch dpkg -i $L/$(cd "$R" && ls erhai-repo_*.deb)
sudo mv "$S/etc/apt/sources.list.d/erhai.sources" "$S$L.sources"
ch apt-get -q update
ch env DEBIAN_FRONTEND=noninteractive apt-get -q -y install --allow-downgrades erhai-desktop
sudo mv "$S$L.sources" "$S/etc/apt/sources.list.d/erhai.sources"
ch sh -c 'rm -f /etc/resolv.conf /etc/resolv.conf.erhai; mv /etc/resolv.conf.orig /etc/resolv.conf 2>/dev/null || :'
ch apt-get -q clean
sudo umount "$S/dev" "$S/proc"; trap - EXIT
sudo rm -rf "$S$L" "$S/etc/apt/sources.list.d/erhai-local.list" \
	"$S/etc/apt/apt.conf.d/zz-erhai-build" "$S/var/lib/apt/lists/_var_cache_erhai-debs_"*
# The default settings of the overlay (*.gschema.override).
ch glib-compile-schemas /usr/share/glib-2.0/schemas
# x86 programs: the x86-64 Ubuntu 24.04 system FEX runs them in, with the
# Adreno 830 Vulkan driver (scripts/fex-rootfs.sh). The OpenGL, Vulkan and
# Wayland calls of 64-bit programs go straight to the tablet's own libraries
# (fex-emu.json); 32-bit programs use the driver in that system. Both draw on
# the GPU.
sudo install -D -m 644 "$WORK/fex-rootfs/erhai-x86.sqsh" "$S/usr/share/fex-emu/RootFS/erhai-x86.sqsh"
sudo install -m 644 "$ROOT/tools/fex-emu.json" "$S/usr/share/fex-emu/Config.json"
# The sensor registry is written by the FastRPC server, which runs as the
# fastrpc user that its package created.
ch chown -R fastrpc:fastrpc /var/lib/hexagonrpcd

# System identity. No user account: with none, GDM starts GNOME's first run
# setup, which creates the owner's account (an administrator).
echo erhai | sudo tee "$S/etc/hostname" >/dev/null
printf '127.0.0.1\tlocalhost\n127.0.1.1\terhai\n::1\tlocalhost ip6-localhost ip6-loopback\n' | sudo tee "$S/etc/hosts" >/dev/null
# OpenCL on the GPU: Mesa offers it only for the drivers named here.
grep -q '^RUSTICL_ENABLE=' "$S/etc/environment" ||
	echo 'RUSTICL_ENABLE=freedreno' | sudo tee -a "$S/etc/environment" >/dev/null
: | sudo tee "$S/etc/fstab" >/dev/null
sudo rm -f "$S/etc/machine-id"; sudo touch "$S/etc/machine-id"
echo "staged $S"
