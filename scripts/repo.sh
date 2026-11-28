#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Add the release built by scripts/system-debs.sh to the APT repository in
# DIR, the copy of what is published at $APT_URL:
#   repo.sh DIR
# DIR/pool/main/          the packages
# DIR/dists/$APT_SUITE/   their index, signed with the key in $APT_KEY
# DIR/boot/REL/           the boot images of each kernel in the pool, as
#                         erhai-boot-REL.zip with their SHA256SUMS: what the
#                         computer that flashes them downloads
# DIR/erhai-repo.deb      the package that sets the repository up on a tablet
# The pool keeps every package of the newest two releases (erhai-desktop and
# the exact versions it depends on): a tablet on any older release upgrades
# straight to the newest one, and the one before stays for going back.
# A version that is in the pool keeps its contents: a package that changed
# needs a new version. DIR changes only when every check passed; nothing is
# uploaded, DIR is published as it is.
set -eu
. "$(dirname "$0")/env.sh"
[ $# = 1 ] || { echo "usage: repo.sh DIR" >&2; exit 2; }
R=$(mkdir -p "$1" && cd "$1" && pwd)
S=$WORK/debs-system
die() { echo "repo.sh: REFUSED: $*" >&2; exit 1; }
[ -s "$S/release.list" ] || die "no release in $S: run scripts/system-debs.sh"
gpg --homedir "$APT_KEY" --list-secret-keys >/dev/null 2>&1 || die "no signing key in $APT_KEY"

# Work on a copy (hard links, so every file written is a new one), replace
# DIR's contents at the end.
T=$(mktemp -d "$R/../.repo-new.XXXXXX")
trap 'rm -rf "$T"' EXIT
(cd "$R" && find . -path ./.git -prune -o -type f -print | cpio -pdl --quiet "$T")
P=$T/pool/main
mkdir -p "$P" "$T/boot" "$T/dists/$APT_SUITE/main/binary-arm64"

# What a package installs: names, types, modes, owners, link targets and
# file contents of both of its archives, not the times or the compression.
contents() {
	python3 -I - "$1" <<'EOF'
import hashlib, io, subprocess, sys, tarfile
def digest(opt):
    data = subprocess.run(['dpkg-deb', opt, sys.argv[1]], capture_output=True, check=True).stdout
    h = hashlib.sha256()
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        for m in sorted(t.getmembers(), key=lambda m: m.name.lstrip('./')):
            h.update(repr((m.name.lstrip('./'), m.type, m.mode, m.uid, m.gid, m.linkname)).encode())
            if m.isfile():
                h.update(hashlib.sha256(t.extractfile(m).read()).digest())
    return h.hexdigest()
print(digest('--ctrl-tarfile'), digest('--fsys-tarfile'))
EOF
}

# ---- add the release ----
while read -r f; do
	src=$S/$f
	if [ -e "$P/$f" ]; then
		cmp -s "$src" "$P/$f" && continue
		[ "$(contents "$src")" = "$(contents "$P/$f")" ] ||
			die "$f is in the repository with other contents: give the changed package a new version"
	else
		cp "$src" "$P/$f"
	fi
done < "$S/release.list"
for d in "$S"/boot/*/; do
	rel=$(basename "$d")
	if [ -d "$T/boot/$rel" ]; then
		cmp -s "$d/SHA256SUMS" "$T/boot/$rel/SHA256SUMS" ||
			die "the boot images of $rel are in the repository with other contents: raise KERNEL_BUILD"
	else
		mkdir -p "$T/boot/$rel"; cp "$d"/* "$T/boot/$rel/"
	fi
done

# ---- keep the newest two releases ----
field() { dpkg-deb -f "$1" "$2"; }
releases=$(for f in "$P"/erhai-desktop_*.deb; do echo "$(field "$f" Version) ${f##*/}"; done |
	python3 -I -c '
import functools, subprocess, sys
def cmp(a, b):
    if a[0] == b[0]: return 0
    return -1 if subprocess.run(["dpkg", "--compare-versions", a[0], "lt", b[0]]).returncode == 0 else 1
rs = sorted((l.split() for l in sys.stdin), key=functools.cmp_to_key(cmp))
for v, f in rs[-2:]: print(f)')
keep=$(mktemp)
for r in $releases; do
	echo "$r" >> "$keep"
	# The exact versions it depends on, and theirs.
	todo=$r
	while [ -n "$todo" ]; do
		next=
		for f in $todo; do
			for nv in $(field "$P/$f" Depends | tr ',' '\n' | sed -n 's/^ *\([^ ]*\) (= \([^)]*\)).*/\1_\2/p'); do
				n=${nv%%_*} v=${nv#*_}; v=${v#*:}
				m=$(ls "$P/${n}_${v}"_*.deb 2>/dev/null | head -n 1)
				[ -n "$m" ] || die "${f%%_*} $(field "$P/$f" Version) needs $n $v, which is not in the repository"
				grep -qx "${m##*/}" "$keep" || { echo "${m##*/}" >> "$keep"; next="$next ${m##*/}"; }
			done
		done
		todo=$next
	done
done
grep -q '^erhai-desktop_' "$keep" || die "no erhai-desktop in the repository"
(cd "$P" && ls) | while read -r f; do grep -qx "$f" "$keep" || rm "$P/$f"; done
for d in "$T"/boot/*/; do
	rel=$(basename "$d")
	grep -q "^linux-image-${rel}_" "$keep" || rm -rf "$d"
done
rm -f "$keep"
newest=$(echo "$releases" | tail -n 1)
repo=$(dpkg-deb -f "$P/$newest" Depends | tr ',' '\n' | sed -n 's/^ *erhai-repo (= \([^)]*\)).*/\1/p')
# New files, never written into one shared with DIR.
rm -f "$T/erhai-repo.deb" "$T/erhai-archive-keyring.gpg" "$T/.nojekyll"
cp "$P/erhai-repo_${repo}_all.deb" "$T/erhai-repo.deb"
gpg --homedir "$APT_KEY" --export > "$T/erhai-archive-keyring.gpg"
: > "$T/.nojekyll"

# ---- the signed index ----
I=$T/dists/$APT_SUITE
rm -f "$I"/Release "$I"/InRelease "$I"/Release.gpg "$I"/main/binary-arm64/Packages*
(cd "$T" && apt-ftparchive packages pool/main > "$I/main/binary-arm64/Packages")
gzip -9nk "$I/main/binary-arm64/Packages"
xz -9k "$I/main/binary-arm64/Packages"
apt-ftparchive -o APT::FTPArchive::Release::Origin=erhai -o APT::FTPArchive::Release::Label=erhai \
	-o APT::FTPArchive::Release::Suite="$APT_SUITE" -o APT::FTPArchive::Release::Codename="$APT_SUITE" \
	-o APT::FTPArchive::Release::Architectures=arm64 -o APT::FTPArchive::Release::Components=main \
	-o APT::FTPArchive::Release::Description="OnePlus Pad 3 Ubuntu" release "$I" > "$T/Release"
mv "$T/Release" "$I/Release"
gpg --homedir "$APT_KEY" --batch --yes --clearsign -o "$I/InRelease" "$I/Release"
gpg --homedir "$APT_KEY" --batch --yes --detach-sign --armor -o "$I/Release.gpg" "$I/Release"

# ---- checks ----
gpgv --keyring "$T/erhai-archive-keyring.gpg" "$I/InRelease" 2>/dev/null || die "InRelease does not verify"
gpgv --keyring "$T/erhai-archive-keyring.gpg" "$I/Release.gpg" "$I/Release" 2>/dev/null || die "Release.gpg does not verify"
dpkg-deb -c "$T/erhai-repo.deb" | grep -q 'usr/share/keyrings/erhai-archive-keyring.gpg' || die "erhai-repo.deb has no key"
dpkg-deb --fsys-tarfile "$T/erhai-repo.deb" | tar -xOf - ./usr/share/keyrings/erhai-archive-keyring.gpg |
	cmp -s - "$T/erhai-archive-keyring.gpg" || die "erhai-repo.deb carries another key than the one signing the index"
for k in "$P"/linux-image-[0-9]*.deb; do
	rel=$(field "$k" Package); rel=${rel#linux-image-}
	[ -f "$T/boot/$rel/SHA256SUMS" ] || die "no boot images of $rel"
	dpkg-deb --fsys-tarfile "$k" | tar -xOf - "./usr/lib/linux-image-$rel/boot.sha256" |
		cmp -s - "$T/boot/$rel/SHA256SUMS" || die "the boot images of $rel are not the ones its package expects"
	(cd "$T/boot/$rel" && unzip -p "erhai-boot-$rel.zip" SHA256SUMS | cmp -s - SHA256SUMS) ||
		die "erhai-boot-$rel.zip does not hold the images of $rel"
	t=$(mktemp -d); (cd "$t" && unzip -q "$T/boot/$rel/erhai-boot-$rel.zip" && sha256sum -c --quiet SHA256SUMS) ||
		{ rm -rf "$t"; die "the images in erhai-boot-$rel.zip do not match their checksums"; }
	rm -rf "$t"
done
# GitHub Pages: at most 100 MiB a file and 1 GiB in all.
big=$(find "$T" -type f -size +95M)
[ -z "$big" ] || die "files over 95 MiB: $big"
total=$(du -sb --exclude=.git "$T" | cut -f1)
[ "$total" -lt $((900 * 1048576)) ] || die "the repository is $((total / 1048576)) MiB, over 900 MiB"

# ---- replace DIR's contents ----
find "$R" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
(cd "$T" && find . -mindepth 1 -maxdepth 1 -exec mv {} "$R"/ \;)
echo "repository $R: releases $(echo "$releases" | sed 's/erhai-desktop_\([^_]*\)_.*/\1/' | tr '\n' ' ')($((total / 1048576)) MiB)"
