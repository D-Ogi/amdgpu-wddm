#!/bin/sh
# Copyright (c) 2026 D-Ogi
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 AND LicenseRef-Nagi-EFI-TPM
# Standalone Linux installer for Nagi EFI (bc250-stage.efi).
#
# Installs, configures, inspects, or removes the BC-250 pre-OS EFI stage on a mounted EFI System
# Partition (NVMe or USB) using standard Linux tools (findmnt, lsblk, efibootmgr). Requires no
# Windows installation, GPU driver, or Control App.
#
# Usage:
#   install-nagi-efi.sh <install|configure|status|uninstall> [options]
#
# Options:
#   --esp <dir>              Mounted EFI System Partition root (auto-detected if omitted)
#   --source <dir>           Directory holding bc250-stage.efi (default: script directory)
#   --next <path>            Chainload target on ESP (e.g. /EFI/systemd/systemd-bootx64.efi)
#   --sb <0|1>               Enable Secure Boot module (default: 1)
#   --sb-mode <audit|enforce> Secure Boot check mode (default: audit)
#   --tpm <0|1>              Enable pre-OS TPM 2.0 module (default: 1)
#   --unlock <0|1>           Enable 8C/16T CPU core unlock (default: 1)
#   --acpi <0|1>             Enable ACPI repair (default: 1)
#   --iommu <0|1>            Enable IOMMU module (default: 1)
#   --log <0|1|line>         Stage log mode (default: 1)
#   --ui-splash <0|1>        Show boot splash (default: 1)
#   --ui-timeout <1500|2500|4000> Menu timeout in ms (default: 4000)
#   --register-boot          Create UEFI NVRAM boot entry via efibootmgr (one-time BootNext by default)
#   --permanent              With --register-boot: keep entry first in BootOrder instead of one-time BootNext
#   --unregister-boot        With uninstall: delete the "Nagi EFI (BC-250)" efibootmgr entry
#   --remove-tpm-state       With uninstall: also remove EFI/BC250/tpm state files (WARNING: erases TPM keys)
#   --label <name>           UEFI boot entry label (default: "Nagi EFI (BC-250)")
#   --dry-run                Print planned actions without writing files or NVRAM
#   -h, --help               Show this help

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

# The additional terms of the EFI loader and of the TPM module. Whoever gets a copy of the loader
# must get this text, so the kit carries the file beside the loader and this script copies it with
# the loader. tools/quality/licence_tags.py keeps the hash below in step with the text; it is the
# hash of the text with LF line endings, as the other programs of this project also read it.
TERMS_FILE="LICENSE-EFI-TPM.md"
TERMS_SHA256="f9d2f1556e84698bb55998ecaf16811f1ff3c6622fec6ebd3b5d90ad5538ac58"

VERB=""
ESP_DIR=""
SRC_DIR="$SCRIPT_DIR"
NEXT_PATH=""
OPT_SB="1"
OPT_SB_MODE="audit"
OPT_SB_WINDOWS="0"
OPT_TPM="1"
OPT_UNLOCK="1"
OPT_ACPI="1"
OPT_IOMMU="1"
OPT_LOG="1"
OPT_UI_SPLASH="1"
OPT_UI_TIMEOUT="4000"
OPT_UI_HOLIDAY="0"
OPT_UI_MASCOT="1"
SET_NEXT=""
SET_SB=""
SET_SB_MODE=""
SET_TPM=""
SET_UNLOCK=""
SET_ACPI=""
SET_IOMMU=""
SET_LOG=""
SET_UI_SPLASH=""
SET_UI_TIMEOUT=""
OPT_REGISTER_BOOT="0"
OPT_PERMANENT="0"
OPT_UNREGISTER_BOOT="0"
OPT_REMOVE_TPM="0"
OPT_DRY_RUN="0"
BOOT_LABEL="Nagi EFI (BC-250)"

usage() {
	sed -n '/^# Standalone/,/^$/p' "$0" | sed 's/^# \{0,1\}//'
}

die() {
	printf 'install-nagi-efi: error: %s\n' "$1" >&2
	exit 1
}

note() {
	printf 'install-nagi-efi: %s\n' "$1"
}

validate_bool() {
	case "$2" in
		0|1) ;;
		*) die "$1 must be 0 or 1 (got: $2)" ;;
	esac
}

is_valid_uefi_path() {
	p="$1"
	case "$p" in
		\\?*) ;;
		*) return 1 ;;
	esac
	[ "${#p}" -lt 260 ] || return 1
	case "$p" in
		*\\) return 1 ;;
		*\\\\*) return 1 ;;
		*\\..\\*|*\\..|*\\.\\*|*\\.) return 1 ;;
		*:*|*\**|*\?*|*\"*|*\<*|*\>*|*\|*) return 1 ;;
		*[[:space:]]*|*[[:cntrl:]]*) return 1 ;;
	esac
	bad_chars=$(printf '%s' "$p" | LC_ALL=C tr -d '\041-\176')
	[ -z "$bad_chars" ] || return 1
	return 0
}

normalize_uefi_path() {
	raw="$1"
	# Convert forward slashes to UEFI backslashes and validate against stage_cfg.c rules.
	norm=$(printf '%s' "$raw" | tr '/' '\\')
	is_valid_uefi_path "$norm" || die "--next must be a safe absolute ASCII UEFI path (<260 chars, no .., //, trailing /, or :*?\"<>|) (got: $raw)"
	printf '%s' "$norm"
}

detect_esp() {
	if [ -n "$ESP_DIR" ]; then
		[ -d "$ESP_DIR" ] || die "ESP directory does not exist: $ESP_DIR"
		printf '%s' "$ESP_DIR"
		return
	fi
	for candidate in /boot/efi /efi /boot; do
		if [ -d "$candidate/EFI" ] || [ -d "$candidate/efi" ]; then
			if command -v findmnt >/dev/null 2>&1; then
				fstype=$(findmnt -no FSTYPE -t vfat,fat,msdos --target "$candidate" 2>/dev/null | tail -n 1 || true)
				case "$fstype" in
					vfat|fat|msdos)
						printf '%s' "$candidate"
						return
						;;
				esac
			else
				printf '%s' "$candidate"
				return
			fi
		fi
	done
	die "could not auto-detect a mounted FAT32 EFI System Partition; pass --esp <mountpoint>"
}

# Find the actual case-preserved path on case-sensitive or case-insensitive ESP filesystems.
esp_efi_root() {
	esp="$1"
	if [ -d "$esp/EFI" ]; then
		printf '%s/EFI' "$esp"
	elif [ -d "$esp/efi" ]; then
		printf '%s/efi' "$esp"
	else
		printf '%s/EFI' "$esp"
	fi
}

detect_next_bootloader() {
	esp="$1"
	stage_src="${2:-}"
	efi_root=$(esp_efi_root "$esp")
	# Prefer standard Linux/SteamOS bootloaders, then removable fallback (skipping self), then Windows Boot Manager.
	for rel in \
		"systemd/systemd-bootx64.efi" \
		"steamos/steamcl.efi" \
		"fedora/shimx64.efi" \
		"fedora/grubx64.efi" \
		"ubuntu/shimx64.efi" \
		"ubuntu/grubx64.efi" \
		"debian/shimx64.efi" \
		"debian/grubx64.efi" \
		"arch/grubx64.efi" \
		"cachyos/grubx64.efi" \
		"endeavouros/grubx64.efi" \
		"Manjaro/grubx64.efi" \
		"opensuse/shim.efi" \
		"opensuse/grubx64.efi" \
		"GRUB/grubx64.efi" \
		"grub/grubx64.efi" \
		"limine/BOOTX64.EFI" \
		"refind/refind_x64.efi" \
		"BOOT/BOOTX64.EFI" \
		"BOOT/bootx64.efi" \
		"Microsoft/Boot/bootmgfw.efi"
	do
		if [ -f "$efi_root/$rel" ]; then
			case "$rel" in
				BOOT/BOOTX64.EFI|BOOT/bootx64.efi)
					if [ -n "$stage_src" ] && [ -f "$stage_src" ] && cmp -s "$efi_root/$rel" "$stage_src" 2>/dev/null; then
						continue
					fi
					;;
			esac
			printf '\\EFI\\%s' "$(printf '%s' "$rel" | tr '/' '\\')"
			return
		fi
	done
	printf ''
}

load_existing_cfg() {
	cfg_file="$1"
	[ -f "$cfg_file" ] || return 0
	bom=$(printf '\357\273\277')
	first=1
	# Strip optional UTF-8 BOM and CR, trim whitespace around key and value, and apply valid keys.
	while IFS= read -r line || [ -n "$line" ]; do
		if [ "$first" = "1" ]; then
			line=${line#"$bom"}
			first=0
		fi
		line=$(printf '%s' "$line" | tr -d '\r')
		# Trim leading whitespace.
		line=${line#"${line%%[! 	]*}"}
		# Trim trailing whitespace.
		line=${line%"${line##*[! 	]}"}
		case "$line" in
			""|\#*) continue ;;
			*=*) ;;
			*) continue ;;
		esac
		k=${line%%=*}
		v=${line#*=}
		k=${k%"${k##*[! 	]}"}
		v=${v#"${v%%[! 	]*}"}
		case "$k" in
			sb) case "$v" in 0|1) OPT_SB="$v" ;; esac ;;
			sb.mode) case "$v" in audit|enforce) OPT_SB_MODE="$v" ;; esac ;;
			sb.windows) case "$v" in 0|1|off) OPT_SB_WINDOWS="$v" ;; esac ;;
			tpm) case "$v" in 0|1) OPT_TPM="$v" ;; esac ;;
			unlock) case "$v" in 0|1) OPT_UNLOCK="$v" ;; esac ;;
			acpi) case "$v" in 0|1) OPT_ACPI="$v" ;; esac ;;
			iommu) case "$v" in 0|1) OPT_IOMMU="$v" ;; esac ;;
			log) case "$v" in 0|1|line) OPT_LOG="$v" ;; esac ;;
			ui.splash) case "$v" in 0|1) OPT_UI_SPLASH="$v" ;; esac ;;
			ui.timeout_ms) case "$v" in 1500|2500|4000) OPT_UI_TIMEOUT="$v" ;; esac ;;
			ui.holiday) case "$v" in 0|1) OPT_UI_HOLIDAY="$v" ;; esac ;;
			ui.mascot) case "$v" in 0|1) OPT_UI_MASCOT="$v" ;; esac ;;
			next) if is_valid_uefi_path "$v"; then NEXT_PATH="$v"; fi ;;
		esac
	done < "$cfg_file"
}

apply_cli_overrides() {
	[ -n "$SET_SB" ] && OPT_SB="$SET_SB"
	[ -n "$SET_SB_MODE" ] && OPT_SB_MODE="$SET_SB_MODE"
	[ -n "$SET_TPM" ] && OPT_TPM="$SET_TPM"
	[ -n "$SET_UNLOCK" ] && OPT_UNLOCK="$SET_UNLOCK"
	[ -n "$SET_ACPI" ] && OPT_ACPI="$SET_ACPI"
	[ -n "$SET_IOMMU" ] && OPT_IOMMU="$SET_IOMMU"
	[ -n "$SET_LOG" ] && OPT_LOG="$SET_LOG"
	[ -n "$SET_UI_SPLASH" ] && OPT_UI_SPLASH="$SET_UI_SPLASH"
	[ -n "$SET_UI_TIMEOUT" ] && OPT_UI_TIMEOUT="$SET_UI_TIMEOUT"
	[ -n "$SET_NEXT" ] && NEXT_PATH="$SET_NEXT"
	return 0
}

build_cfg_text() {
	next_val="$1"
	printf 'sb=%s\n' "$OPT_SB"
	printf 'sb.mode=%s\n' "$OPT_SB_MODE"
	printf 'sb.windows=%s\n' "$OPT_SB_WINDOWS"
	printf 'tpm=%s\n' "$OPT_TPM"
	printf 'unlock=%s\n' "$OPT_UNLOCK"
	printf 'acpi=%s\n' "$OPT_ACPI"
	printf 'iommu=%s\n' "$OPT_IOMMU"
	printf 'log=%s\n' "$OPT_LOG"
	printf 'ui.splash=%s\n' "$OPT_UI_SPLASH"
	printf 'ui.timeout_ms=%s\n' "$OPT_UI_TIMEOUT"
	printf 'ui.holiday=%s\n' "$OPT_UI_HOLIDAY"
	printf 'ui.mascot=%s\n' "$OPT_UI_MASCOT"
	if [ -n "$next_val" ]; then
		printf 'next=%s\n' "$next_val"
	fi
}

write_cfg_atomic() {
	dest="$1"
	text="$2"
	tmp="${dest}.tmp.$$"
	printf '%s\n' "$text" > "$tmp" || { rm -f "$tmp"; die "failed to write $tmp"; }
	mv -f "$tmp" "$dest" || { rm -f "$tmp"; die "failed to replace $dest"; }
}

register_uefi_boot() {
	esp="$1"
	[ -d /sys/firmware/efi ] || die "--register-boot requires a UEFI-booted Linux system (/sys/firmware/efi absent)"
	command -v efibootmgr >/dev/null 2>&1 || die "--register-boot requires efibootmgr"
	command -v findmnt >/dev/null 2>&1 || die "--register-boot requires findmnt"
	command -v lsblk >/dev/null 2>&1 || die "--register-boot requires lsblk"

	dev=$(findmnt -no SOURCE -t vfat,fat,msdos --target "$esp" 2>/dev/null | tail -n 1 || true)
	[ -n "$dev" ] || die "cannot determine block device for ESP $esp"
	parent=$(lsblk -no PKNAME "$dev" 2>/dev/null | head -n 1 || true)
	partnum=$(lsblk -no PARTN "$dev" 2>/dev/null | head -n 1 || true)
	if [ -z "$partnum" ]; then
		dev_base=$(basename -- "$dev")
		if [ -r "/sys/class/block/$dev_base/partition" ]; then
			partnum=$(tr -d '[:space:]' < "/sys/class/block/$dev_base/partition" || true)
		fi
	fi
	[ -n "$parent" ] && [ -n "$partnum" ] || die "cannot determine parent disk and partition number for $dev"
	disk="/dev/$parent"

	if [ "$OPT_DRY_RUN" = "1" ]; then
		if [ "$OPT_PERMANENT" = "1" ]; then
			note "[dry-run] efibootmgr --create --disk $disk --part $partnum --label \"$BOOT_LABEL\" --loader '\\EFI\\BC250\\bc250-stage.efi'"
		else
			note "[dry-run] efibootmgr --create-only --disk $disk --part $partnum --label \"$BOOT_LABEL\" --loader '\\EFI\\BC250\\bc250-stage.efi' && set BootNext"
		fi
		return
	fi

	if [ "$OPT_PERMANENT" = "1" ]; then
		efibootmgr --create --disk "$disk" --part "$partnum" --label "$BOOT_LABEL" \
			--loader '\EFI\BC250\bc250-stage.efi'
	else
		before_nums=$(efibootmgr 2>/dev/null | awk '
			$1 ~ /^Boot[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]\*?$/ {
				sub(/^Boot/, "", $1); sub(/\*$/, "", $1); print $1
			}' || true)
		out=$(efibootmgr --create-only --disk "$disk" --part "$partnum" --label "$BOOT_LABEL" \
			--loader '\EFI\BC250\bc250-stage.efi')
		printf '%s\n' "$out"
		bootnum=$(printf '%s\n' "$out" | awk -v lbl="$BOOT_LABEL" -v prev="$before_nums" '
			BEGIN {
				n = split(prev, arr, /[ \t\r\n]+/)
				for (i = 1; i <= n; i++) if (arr[i] != "") seen[arr[i]] = 1
			}
			index($0, lbl) > 0 && $1 ~ /^Boot[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]\*?$/ {
				id = $1; sub(/^Boot/, "", id); sub(/\*$/, "", id)
				last = id
				if (!(id in seen)) newest = id
			}
			END {
				if (newest != "") print newest
				else if (last != "") print last
			}')
		[ -n "$bootnum" ] || die "created UEFI boot entry for \"$BOOT_LABEL\" but could not determine its BootNum to set BootNext"
		efibootmgr --bootnext "$bootnum"
		note "scheduled one-time BootNext=$bootnum (use --permanent to place first in BootOrder)"
	fi
}

unregister_uefi_boot() {
	[ -d /sys/firmware/efi ] || die "--unregister-boot requires a UEFI-booted Linux system (/sys/firmware/efi absent)"
	command -v efibootmgr >/dev/null 2>&1 || die "--unregister-boot requires efibootmgr"
	nums=$(efibootmgr | awk -v lbl="$BOOT_LABEL" '
		index($0, lbl) > 0 && $1 ~ /^Boot[0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f][0-9A-Fa-f]\*?$/ {
			sub(/^Boot/, "", $1); sub(/\*$/, "", $1); print $1
		}')
	if [ -z "$nums" ]; then
		note "no efibootmgr entry found matching label \"$BOOT_LABEL\""
		return
	fi
	for n in $nums; do
		if [ "$OPT_DRY_RUN" = "1" ]; then
			note "[dry-run] efibootmgr --bootnum $n --delete-bootnum"
		else
			efibootmgr --bootnum "$n" --delete-bootnum
		fi
	done
}

# ---- parse arguments -----------------------------------------------------------------------------

if [ $# -eq 0 ]; then
	usage
	exit 2
fi

case "$1" in
	-h|--help)
		usage
		exit 0
		;;
	install|configure|status|uninstall)
		VERB="$1"
		shift
		;;
	*)
		die "unknown command: $1 (expected install, configure, status, or uninstall)"
		;;
esac

while [ $# -gt 0 ]; do
	case "$1" in
		--esp)
			[ $# -ge 2 ] || die "--esp requires a directory"
			ESP_DIR="$2"; shift 2 ;;
		--source)
			[ $# -ge 2 ] || die "--source requires a directory"
			SRC_DIR="$2"; shift 2 ;;
		--next)
			[ $# -ge 2 ] || die "--next requires a path"
			SET_NEXT=$(normalize_uefi_path "$2"); shift 2 ;;
		--sb)
			[ $# -ge 2 ] || die "--sb requires 0 or 1"
			validate_bool "--sb" "$2"; SET_SB="$2"; shift 2 ;;
		--sb-mode)
			[ $# -ge 2 ] || die "--sb-mode requires audit or enforce"
			case "$2" in audit|enforce) ;; *) die "--sb-mode must be audit or enforce" ;; esac
			SET_SB_MODE="$2"; shift 2 ;;
		--tpm)
			[ $# -ge 2 ] || die "--tpm requires 0 or 1"
			validate_bool "--tpm" "$2"; SET_TPM="$2"; shift 2 ;;
		--unlock)
			[ $# -ge 2 ] || die "--unlock requires 0 or 1"
			validate_bool "--unlock" "$2"; SET_UNLOCK="$2"; shift 2 ;;
		--acpi)
			[ $# -ge 2 ] || die "--acpi requires 0 or 1"
			validate_bool "--acpi" "$2"; SET_ACPI="$2"; shift 2 ;;
		--iommu)
			[ $# -ge 2 ] || die "--iommu requires 0 or 1"
			validate_bool "--iommu" "$2"; SET_IOMMU="$2"; shift 2 ;;
		--log)
			[ $# -ge 2 ] || die "--log requires 0, 1, or line"
			case "$2" in 0|1|line) ;; *) die "--log must be 0, 1, or line" ;; esac
			SET_LOG="$2"; shift 2 ;;
		--ui-splash)
			[ $# -ge 2 ] || die "--ui-splash requires 0 or 1"
			validate_bool "--ui-splash" "$2"; SET_UI_SPLASH="$2"; shift 2 ;;
		--ui-timeout)
			[ $# -ge 2 ] || die "--ui-timeout requires 1500, 2500, or 4000"
			case "$2" in 1500|2500|4000) ;; *) die "--ui-timeout must be 1500, 2500, or 4000" ;; esac
			SET_UI_TIMEOUT="$2"; shift 2 ;;
		--register-boot)
			OPT_REGISTER_BOOT="1"; shift ;;
		--permanent)
			OPT_PERMANENT="1"; shift ;;
		--unregister-boot)
			OPT_UNREGISTER_BOOT="1"; shift ;;
		--remove-tpm-state)
			OPT_REMOVE_TPM="1"; shift ;;
		--label)
			[ $# -ge 2 ] || die "--label requires a string"
			BOOT_LABEL="$2"; shift 2 ;;
		--dry-run)
			OPT_DRY_RUN="1"; shift ;;
		-h|--help)
			usage; exit 0 ;;
		*)
			die "unknown option: $1" ;;
	esac
done

# The terms in the source directory, read before the first write. A file with the right name and a
# title alone would leave the reader of the disk without the terms, so the bytes are compared with
# the hash when a program of the system can give it.
terms_source() {
	src="$SRC_DIR/$TERMS_FILE"
	[ -f "$src" ] || die "$TERMS_FILE not found in $SRC_DIR: the loader goes on a disk only together with its additional terms"
	if command -v sha256sum >/dev/null 2>&1; then
		said=$(tr -d '\r' < "$src" | sha256sum | cut -d ' ' -f 1)
		if [ "$said" != "$TERMS_SHA256" ]; then
			die "$src does not hold the additional terms of the loader"
		fi
	fi
	printf '%s' "$src"
}

ESP=$(detect_esp)
EFI_ROOT=$(esp_efi_root "$ESP")
DEST_DIR="$EFI_ROOT/BC250"

# ---- execute verb --------------------------------------------------------------------------------

case "$VERB" in
	status)
		note "ESP: $ESP"
		if [ -f "$DEST_DIR/bc250-stage.efi" ]; then
			sz=$(wc -c < "$DEST_DIR/bc250-stage.efi" | tr -d '[:space:]')
			note "stage: installed ($DEST_DIR/bc250-stage.efi, $sz bytes)"
		else
			note "stage: not installed"
		fi
		if [ -f "$DEST_DIR/bc250-stage.cfg" ]; then
			note "config: present ($DEST_DIR/bc250-stage.cfg)"
			sed 's/^/  /' "$DEST_DIR/bc250-stage.cfg"
		else
			note "config: absent (stage uses built-in defaults)"
		fi
		for esl in db.esl dbx.esl pk.esl kek.esl; do
			if [ -f "$DEST_DIR/$esl" ]; then
				note "database: $esl present"
			fi
		done
		if [ -f "$DEST_DIR/$TERMS_FILE" ]; then
			note "terms: $TERMS_FILE present ($DEST_DIR/$TERMS_FILE)"
		else
			note "terms: $TERMS_FILE absent"
		fi
		tpm_a="absent"; tpm_b="absent"
		[ -f "$DEST_DIR/tpm/state-a.bin" ] && tpm_a="present"
		[ -f "$DEST_DIR/tpm/state-b.bin" ] && tpm_b="present"
		note "tpm-state: state-a.bin=$tpm_a state-b.bin=$tpm_b"
		if [ -d /sys/firmware/efi ] && command -v efibootmgr >/dev/null 2>&1; then
			entry=$(efibootmgr 2>/dev/null | grep -F -- "$BOOT_LABEL" || true)
			if [ -n "$entry" ]; then
				note "efibootmgr: $entry"
			else
				note "efibootmgr: no entry matching \"$BOOT_LABEL\""
			fi
		fi
		;;

	install)
		apply_cli_overrides
		STAGE_SRC="$SRC_DIR/bc250-stage.efi"
		[ -f "$STAGE_SRC" ] || die "bc250-stage.efi not found in $SRC_DIR (pass --source <dir>)"
		TERMS_SRC=$(terms_source)
		if [ "$OPT_SB_MODE" = "enforce" ]; then
			if [ ! -f "$SRC_DIR/db.esl" ] && [ ! -f "$DEST_DIR/db.esl" ]; then
				die "--sb-mode enforce requires db.esl in $SRC_DIR or $DEST_DIR"
			fi
			if [ ! -f "$SRC_DIR/dbx.esl" ] && [ ! -f "$DEST_DIR/dbx.esl" ]; then
				die "--sb-mode enforce requires dbx.esl in $SRC_DIR or $DEST_DIR"
			fi
		fi
		if [ -z "$NEXT_PATH" ]; then
			NEXT_PATH=$(detect_next_bootloader "$ESP" "$STAGE_SRC")
			if [ -n "$NEXT_PATH" ]; then
				note "auto-detected chainload target: $NEXT_PATH"
			else
				note "no bootloader auto-detected; bc250-stage.cfg will omit next= (stage default)"
			fi
		fi
		CFG_TEXT=$(build_cfg_text "$NEXT_PATH")
		if [ "$OPT_DRY_RUN" = "1" ]; then
			note "[dry-run] mkdir -p $DEST_DIR"
			note "[dry-run] copy $STAGE_SRC -> $DEST_DIR/bc250-stage.efi"
			for esl in db.esl dbx.esl pk.esl kek.esl; do
				if [ -f "$SRC_DIR/$esl" ]; then
					note "[dry-run] copy $SRC_DIR/$esl -> $DEST_DIR/$esl"
				fi
			done
			note "[dry-run] copy $TERMS_SRC -> $DEST_DIR/$TERMS_FILE"
			note "[dry-run] write $DEST_DIR/bc250-stage.cfg:"
			printf '%s\n' "$CFG_TEXT" | sed 's/^/  /'
			note "[dry-run] existing $DEST_DIR/tpm/ state files preserved"
		else
			mkdir -p "$DEST_DIR"
			cp "$STAGE_SRC" "$DEST_DIR/bc250-stage.efi"
			for esl in db.esl dbx.esl pk.esl kek.esl; do
				if [ -f "$SRC_DIR/$esl" ]; then
					cp "$SRC_DIR/$esl" "$DEST_DIR/$esl"
				fi
			done
			cp "$TERMS_SRC" "$DEST_DIR/$TERMS_FILE"
			write_cfg_atomic "$DEST_DIR/bc250-stage.cfg" "$CFG_TEXT"
			note "installed bc250-stage.efi, $TERMS_FILE and bc250-stage.cfg into $DEST_DIR (TPM state preserved)"
		fi
		if [ "$OPT_REGISTER_BOOT" = "1" ]; then
			register_uefi_boot "$ESP"
		fi
		;;

	configure)
		[ -d "$DEST_DIR" ] || die "$DEST_DIR does not exist; run install first"
		load_existing_cfg "$DEST_DIR/bc250-stage.cfg"
		apply_cli_overrides
		if [ "$OPT_SB_MODE" = "enforce" ]; then
			[ -f "$DEST_DIR/db.esl" ] || die "--sb-mode enforce requires $DEST_DIR/db.esl"
			[ -f "$DEST_DIR/dbx.esl" ] || die "--sb-mode enforce requires $DEST_DIR/dbx.esl"
		fi
		CFG_TEXT=$(build_cfg_text "$NEXT_PATH")
		if [ "$OPT_DRY_RUN" = "1" ]; then
			note "[dry-run] write $DEST_DIR/bc250-stage.cfg:"
			printf '%s\n' "$CFG_TEXT" | sed 's/^/  /'
		else
			write_cfg_atomic "$DEST_DIR/bc250-stage.cfg" "$CFG_TEXT"
			note "updated $DEST_DIR/bc250-stage.cfg"
		fi
		;;

	uninstall)
		if [ "$OPT_UNREGISTER_BOOT" = "1" ]; then
			unregister_uefi_boot
		fi
		for f in bc250-stage.efi bc250-stage.cfg db.esl dbx.esl pk.esl kek.esl core-unlock.mark bc250-stage.log; do
			if [ -f "$DEST_DIR/$f" ]; then
				if [ "$OPT_DRY_RUN" = "1" ]; then
					note "[dry-run] rm $DEST_DIR/$f"
				else
					rm -f "$DEST_DIR/$f"
				fi
			fi
		done
		if [ "$OPT_REMOVE_TPM" = "1" ]; then
			if [ -d "$DEST_DIR/tpm" ]; then
				if [ "$OPT_DRY_RUN" = "1" ]; then
					note "[dry-run] rm -rf $DEST_DIR/tpm"
				else
					rm -rf "$DEST_DIR/tpm"
				fi
			fi
		else
			if [ -d "$DEST_DIR/tpm" ]; then
				note "preserved $DEST_DIR/tpm (pass --remove-tpm-state to remove sealed TPM state)"
			fi
		fi
		if [ "$OPT_DRY_RUN" != "1" ] && [ -d "$DEST_DIR" ]; then
			rmdir "$DEST_DIR" 2>/dev/null || true
		fi
		note "uninstall complete"
		;;
esac
