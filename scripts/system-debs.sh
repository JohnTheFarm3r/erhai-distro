#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build the packages that make up one release of the system, into
# $WORK/debs-system:
#   linux-image-REL    the kernel (scripts/kernel.sh): its modules, the image
#                      and the checksums of the boot images built for it
#   linux-image-erhai  the kernel of this release
#   erhai-face-models  the face detection and recognition models
#   erhai-repo         the APT repository of this build: its source, signing
#                      key ($APT_KEY) and pins
#   erhai-desktop      the files in overlay/, at the version in
#                      overlay/usr/lib/erhai-release, depending on the exact
#                      versions of everything above and of the hardware
#                      packages ($WORK/debs) installed on the tablet
# release.list names every package of the release, boot/REL/ holds the boot
# images for the computer that flashes them (erhai-boot-REL.zip and their
# SHA256SUMS). Builds the boot images (scripts/images.sh with SKIP_ROOT=1).
# Needs scripts/kernel.sh, debs.sh and ubuntu-base.sh, and initramfs.sh's
# inputs (scripts/firmware.sh, initrd-root.sh).
set -eu
. "$(dirname "$0")/env.sh"
D=$WORK/debs-system
I=$OUT/install
MAINT='JohnTheFarm3r <104281500+JohnTheFarm3r@users.noreply.github.com>'
die() { echo "system-debs.sh: $*" >&2; exit 1; }

rel=$(cat "$KERNEL_OUT/include/config/kernel.release")
case $rel in *-erhai$KERNEL_BUILD) ;; *) die "kernel $rel is not build $KERNEL_BUILD: run scripts/kernel.sh" ;; esac
[ -d "$MODROOT/lib/modules/$rel/kernel" ] || die "no modules of $rel in $MODROOT: run scripts/kernel.sh"
# 7.4.0-rc2-erhai1 is 7.4.0~rc2-erhai1: a release candidate sorts before
# its release.
kver=$(echo "${rel%-erhai*}" | sed 's/-/~/')-erhai$KERNEL_BUILD
ver=$(sed -n 's/^VERSION=//p' "$ROOT/overlay/usr/lib/erhai-release")
[ -n "$ver" ] || die "no VERSION in overlay/usr/lib/erhai-release"
gpg --homedir "$APT_KEY" --list-secret-keys >/dev/null 2>&1 || die "no signing key in $APT_KEY"

SKIP_ROOT=1 "$ROOT/scripts/images.sh" >/dev/null
grep -aq "Linux version $rel " "$I/boot.img" || die "$I/boot.img does not carry the kernel $rel"

rm -rf "$D"; mkdir -p "$D"
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
# pkg NAME VERSION ARCH DIR [FIELDS]: build DIR into $D. Files under etc/
# are configuration files (kept when the owner changed them) unless DIR
# lists them in DEBIAN/conffiles itself.
pkg() {
	n=$1 v=$2 a=$3 r=$4; shift 4
	mkdir -p "$r/DEBIAN"
	if [ ! -e "$r/DEBIAN/conffiles" ] && [ -d "$r/etc" ]; then
		(cd "$r" && find etc -type f | LC_ALL=C sort | sed 's|^|/|') > "$r/DEBIAN/conffiles"
		[ -s "$r/DEBIAN/conffiles" ] || rm "$r/DEBIAN/conffiles"
	fi
	{
		echo "Package: $n"
		echo "Version: $v"
		echo "Architecture: $a"
		echo "Maintainer: $MAINT"
		echo "Installed-Size: $(du -sk --exclude=DEBIAN "$r" | cut -f1)"
		for f do echo "$f"; done
	} > "$r/DEBIAN/control"
	for s in postinst prerm postrm; do [ -f "$r/DEBIAN/$s" ] && chmod 755 "$r/DEBIAN/$s"; done
	dpkg-deb --root-owner-group -Zxz --build "$r" "$D/${n}_${v}_$a.deb" >/dev/null
	echo "${n}_${v}_$a.deb" >> "$D/release.list"
}

# ---- the boot images ----
B=$D/boot/$rel
mkdir -p "$B"
for f in boot.img vendor_boot.img init_boot.img; do cp "$I/$f" "$B/"; done
(cd "$B" && sha256sum boot.img vendor_boot.img init_boot.img > SHA256SUMS &&
	zip -q -9 -X "erhai-boot-$rel.zip" boot.img vendor_boot.img init_boot.img SHA256SUMS &&
	rm boot.img vendor_boot.img init_boot.img)

# ---- linux-image-REL ----
k=$t/kernel
mkdir -p "$k/usr/lib/modules" "$k/boot" "$k/usr/lib/linux-image-$rel"
cp -a "$MODROOT/lib/modules/$rel" "$k/usr/lib/modules/"
# The module indexes are written by depmod on the tablet.
find "$k/usr/lib/modules/$rel" -maxdepth 1 -name 'modules.*' ! -name modules.order \
	! -name modules.builtin ! -name modules.builtin.modinfo -delete
install -m 644 "$KERNEL_OUT/arch/arm64/boot/Image" "$k/boot/vmlinuz-$rel"
install -m 644 "$KERNEL_OUT/.config" "$k/boot/config-$rel"
cp "$B/SHA256SUMS" "$k/usr/lib/linux-image-$rel/boot.sha256"
cat > "$k/DEBIAN.postinst" <<EOF
#!/bin/sh
set -e
if [ "\$1" = configure ]; then
	depmod -a $rel
	if [ -d /run/systemd/system ] && [ -x /usr/sbin/erhai-kernel ]; then
		/usr/sbin/erhai-kernel check || :
	fi
fi
EOF
# Neither the running kernel nor the flashed one can be removed: the next
# boot would start a kernel without its modules.
cat > "$k/DEBIAN.prerm" <<EOF
#!/bin/sh
set -e
[ "\$1" = remove ] || exit 0
if [ "\$(uname -r)" = $rel ]; then
	echo "linux-image-$rel: this kernel is running; start another one before removing it." >&2
	exit 1
fi
s=\$(qbootctl -c 2>/dev/null | sed -n 's/.*Current slot: _\\([ab]\\).*/\\1/p')
if [ -n "\$s" ]; then
	now=\$(for p in boot vendor_boot init_boot; do
		echo "\$(sha256sum < /dev/disk/by-partlabel/\${p}_\$s | cut -c1-64)  \$p.img"
	done | sort)
	if [ "\$now" = "\$(sort /usr/lib/linux-image-$rel/boot.sha256)" ]; then
		echo "linux-image-$rel: this kernel is flashed; flash another kernel before removing it." >&2
		exit 1
	fi
fi
EOF
cat > "$k/DEBIAN.postrm" <<EOF
#!/bin/sh
set -e
case "\$1" in
remove|purge)
	rm -f /usr/lib/modules/$rel/modules.*
	rmdir --ignore-fail-on-non-empty /usr/lib/modules/$rel 2>/dev/null || :
	if [ -d /run/systemd/system ] && [ -x /usr/sbin/erhai-kernel ]; then
		/usr/sbin/erhai-kernel check || :
	fi
	;;
esac
EOF
mkdir -p "$k/DEBIAN"
for s in postinst prerm postrm; do mv "$k/DEBIAN.$s" "$k/DEBIAN/$s"; done
pkg "linux-image-$rel" "$kver" arm64 "$k" \
	"Section: kernel" "Priority: optional" "Depends: kmod" \
	"Description: Linux kernel $rel for the OnePlus Pad 3" \
	" The kernel modules and image. It starts once the boot images built for" \
	" it are flashed with fastboot, see erhai-kernel."
m=$t/meta
mkdir -p "$m"
pkg linux-image-erhai "$kver" arm64 "$m" \
	"Section: kernel" "Priority: optional" "Depends: linux-image-$rel (= $kver)" \
	"Description: Linux kernel for the OnePlus Pad 3" \
	" Depends on the newest kernel, so that it is installed with the updates."

# ---- erhai-face-models ----
M=$WORK/face-models; mkdir -p "$M"
f=$t/face
while read -r p sum; do
	n=${p##*/}
	[ -f "$M/$n" ] || curl -fsSL -o "$M/$n" "https://media.githubusercontent.com/media/opencv/opencv_zoo/main/models/$p"
	echo "$sum  $M/$n" | sha256sum -c --quiet
	install -D -m 644 "$M/$n" "$f/usr/share/erhai-face/$n"
done <<EOF
face_detection_yunet/face_detection_yunet_2023mar.onnx 8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4
face_recognition_sface/face_recognition_sface_2021dec.onnx 0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79
EOF
pkg erhai-face-models 1 all "$f" \
	"Section: misc" "Priority: optional" \
	"Description: face unlock models for the OnePlus Pad 3" \
	" YuNet face detection and SFace face recognition (Apache-2.0)."

# ---- erhai-repo ----
r=$t/repo
mkdir -p "$r/etc/apt/sources.list.d" "$r/etc/apt/preferences.d" "$r/usr/share/keyrings"
gpg --homedir "$APT_KEY" --export > "$r/usr/share/keyrings/erhai-archive-keyring.gpg"
cat > "$r/etc/apt/sources.list.d/erhai.sources" <<EOF
Types: deb
URIs: $APT_URL
Suites: $APT_SUITE
Components: main
Architectures: arm64
Signed-By: /usr/share/keyrings/erhai-archive-keyring.gpg
EOF
cat > "$r/etc/apt/preferences.d/erhai.pref" <<'EOF'
# The packages of this build are the ones tested on the tablet: they are
# preferred over Ubuntu's, also when Ubuntu has a newer version.
Package: *
Pin: release o=erhai
Pin-Priority: 1001
EOF
# Replaces the file of the base system, which kept every kernel out,
# including this build's own.
cat > "$r/etc/apt/preferences.d/erhai-no-pc-boot" <<'EOF'
# Ubuntu's packages that make no sense on this tablet: its kernels and
# firmware (the kernel comes from this build, the firmware from the tablet),
# PC boot loaders and the hardware enablement of other Qualcomm devices.
Package: linux-image-* linux-modules-* linux-headers-* linux-generic* linux-firmware* grub-* shim-signed* flash-kernel hwe-qcom-* ubuntu-x1e-settings*
Pin: release o=Ubuntu
Pin-Priority: -1
EOF
printf '/etc/apt/sources.list.d/erhai.sources\n/etc/apt/preferences.d/erhai.pref\n' > "$t/repo.conffiles"
mkdir -p "$r/DEBIAN"; mv "$t/repo.conffiles" "$r/DEBIAN/conffiles"
pkg erhai-repo 1 all "$r" \
	"Section: admin" "Priority: optional" \
	"Description: APT repository of the OnePlus Pad 3 build" \
	" Updates of the system, the kernel and the hardware support from" \
	" $APT_URL, signed with its key."

# ---- erhai-desktop ----
# The hardware packages installed on the tablet: the rebuilt versions of
# packages of the base system, and the ones packages/*/install names.
dpkg-query --admindir="$WORK/ubuntu-base/var/lib/dpkg" -W -f '${Package}\n' > "$t/base"
cat "$ROOT"/packages/*/install 2>/dev/null >> "$t/base"
sort -u "$t/base" -o "$t/base"
# The packages of each recipe's last build (debs.sh), not older ones left in
# the directory.
# With them, the packages of these builds that they depend on.
cat "$WORK"/debs/*.list | sort -u | while read -r f; do
	printf '%s\t%s\t%s\t%s, %s\n' "$(dpkg-deb -f "$WORK/debs/$f" Package)" \
		"$(dpkg-deb -f "$WORK/debs/$f" Version)" "$f" \
		"$(dpkg-deb -f "$WORK/debs/$f" Pre-Depends)" "$(dpkg-deb -f "$WORK/debs/$f" Depends)"
done > "$t/all"
python3 -I - "$t/all" "$t/base" > "$t/hw" <<'EOF2'
import re, sys
pk = {}
for l in open(sys.argv[1]):
    n, v, f, d = l.rstrip('\n').split('\t')
    deps = {re.split(r'[ (:]', a.strip())[0] for a in re.split(r'[,|]', d) if a.strip()}
    pk[n] = (v, f, deps)
todo = [n for n in open(sys.argv[2]).read().split() if n in pk]
seen = set()
while todo:
    n = todo.pop()
    if n in seen:
        continue
    seen.add(n)
    todo += [d for d in pk[n][2] if d in pk]
for n in sorted(seen):
    print(n, pk[n][0], pk[n][1])
EOF2
[ -s "$t/hw" ] || die "no hardware packages in $WORK/debs"
[ "$(cut -d' ' -f1 "$t/hw" | sort | uniq -d)" = "" ] || die "$WORK/debs holds two versions of a package"
deps="erhai-repo (= 1), erhai-face-models (= 1), linux-image-erhai (= $kver), libnotify-bin"
while read -r n v f; do
	deps="$deps, $n (= $v)"
	cp "$WORK/debs/$f" "$D/"
	echo "${f##*/}" >> "$D/release.list"
done < "$t/hw"
o=$t/desktop
mkdir -p "$o"
cp -a "$ROOT/overlay/." "$o/"
cat > "$o/DEBIAN.postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = configure ]; then
	pam-auth-update --package
	if [ -d /run/systemd/system ]; then
		systemctl daemon-reload || :
		udevadm control --reload-rules || :
		/usr/sbin/erhai-kernel check || :
	fi
fi
EOF
cat > "$o/DEBIAN.prerm" <<'EOF'
#!/bin/sh
set -e
# Face unlock leaves the login and sudo prompts before its files go.
[ "$1" != remove ] || pam-auth-update --package --remove erhai-face
EOF
mkdir -p "$o/DEBIAN"
for s in postinst prerm; do mv "$o/DEBIAN.$s" "$o/DEBIAN/$s"; done
pkg erhai-desktop "$ver" arm64 "$o" \
	"Section: metapackages" "Priority: optional" "Depends: $deps" \
	"Description: Ubuntu for the OnePlus Pad 3" \
	" The configuration of the tablet and the exact versions of the kernel" \
	" and the hardware packages of this release."
sort -o "$D/release.list" "$D/release.list"
echo "system packages of $ver with kernel $rel ($kver): $(wc -l < "$D/release.list") packages in $D"
