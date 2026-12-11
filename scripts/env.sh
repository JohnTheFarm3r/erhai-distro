# SPDX-License-Identifier: GPL-2.0-only
# Paths shared by the build scripts. Override any of them in the environment.
ROOT=$(cd "$(dirname "$0")/.." && pwd)
: "${WORK:=$HOME/erhai-work}"                 # all build output
: "${BACKUP:=$WORK/backup}"                   # partition images read from your own tablet
: "${SLOT:=a}"                                # the slot they were read from (fastboot getvar current-slot)
: "${KERNEL_SRC:=$HOME/erhai-linux}"          # erhai-linux checkout
: "${KERNEL_OUT:=$WORK/kernel-out}"
: "${MODROOT:=$WORK/modroot}"
: "${FWROOT:=$WORK/fwroot}"
: "${OUT:=$WORK/out}"
: "${MKBOOTIMG:=mkbootimg}"                   # AOSP mkbootimg
: "${AVBTOOL:=avbtool}"                       # AOSP avbtool
: "${AVB_KEY:=$WORK/keys/avb-boot-rsa4096.pem}"
: "${BUSYBOX:=$WORK/busybox}"                 # static arm64 busybox
: "${CROSS_COMPILE:=aarch64-linux-gnu-}"
: "${APT_KEY:=$WORK/keys/apt}"                # GnuPG home holding the APT repository's signing key
# Where the APT repository of this build is published (scripts/repo.sh), and
# its suite, the Ubuntu release it belongs to.
APT_URL=https://johnthefarm3r.github.io/erhai-apt
APT_SUITE=resolute
# The kernel's build number: part of its release name (7.4.0-rc2-erhaiN) and
# of its package linux-image-7.4.0-rc2-erhaiN. Every kernel that is published
# gets a new one, also when only its boot images changed.
KERNEL_BUILD=7
export CROSS_COMPILE
# Kernel command line of the installed system.
CMDLINE="rdinit=/init cma=256M erhai.root=userdata erhai.timeout=0 erhai.maxtemp=0 panic=60 mem_sleep_default=s2idle fbcon=font:TER16x32 quiet loglevel=3 splash vt.global_cursor_default=0 systemd.show_status=auto rd.udev.log_level=3 systemd.gpt_auto=0"
mkdir -p "$WORK" "$OUT"
# The slow steps keep a fingerprint of their inputs next to their output and
# are skipped when nothing changed; ERHAI_REBUILD=1 runs them anyway.
#   unchanged NAME OUTPUT FILE...  true when OUTPUT exists from these FILEs
#   finished NAME FILE...          records the fingerprint after a run
fingerprint() { cat "$@" | sha256sum | cut -d' ' -f1; }
unchanged() {
	n=$1 o=$2; shift 2
	[ "${ERHAI_REBUILD:-0}" != 1 ] && [ -e "$o" ] &&
	[ "$(cat "$WORK/$n.stamp" 2>/dev/null)" = "$(fingerprint "$@")" ] &&
	echo "$n: unchanged"
}
finished() { n=$1; shift; fingerprint "$@" > "$WORK/$n.stamp"; }
