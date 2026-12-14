#!/bin/bash
# emulator/ibox/qemu_run.sh - QEMU ARM Launcher for iBox TCU Emulation
#
# Launches QEMU ARM (ARMv7 Cortex-A9 / Cortex-A8) to boot authentic iBox
# Android 2.3.4 userspace with attached sparse eMMC disk image.
#
# Default configuration:
#   Machine:    vexpress-a9 (or realview-pb-a8)
#   Memory:     512 MB
#   Disk:       build/images/ibox_disk.raw (eMMC mmcblk0)
#   Serial:     UART0 on tcp:127.0.0.1:31550 (or stdio)
#   Network:    LAN9118 with ADB (31594, 5555) & Framebridge (5299) forwarded
#   Cmdline:    console=ttyAMA0,115200 androidboot.hardware=ibox init=/init

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# Default configurations
MACHINE="${MACHINE:-vexpress-a9}"
RAM="${RAM:-512M}"
CPU=""
DISK_IMAGE="${DISK_IMAGE:-${ROOT_DIR}/build/images/ibox_disk.raw}"
KERNEL="${KERNEL:-${ROOT_DIR}/build/images/zImage}"
INITRD="${INITRD:-${ROOT_DIR}/build/images/ramdisk.cpio.gz}"
SERIAL_MODE="${SERIAL_MODE:-tcp}"
SERIAL_PORT="${SERIAL_PORT:-31550}"
DISPLAY_MODE="${DISPLAY_MODE:-none}"
DAEMON=0
DRY_RUN=0
EXTRA_CMDLINE=""

# Parse command line flags
while [[ $# -gt 0 ]]; do
  case "$1" in
    --machine|-m)
      MACHINE="$2"
      shift 2
      ;;
    --ram|-r)
      RAM="$2"
      shift 2
      ;;
    --disk|-d)
      DISK_IMAGE="$2"
      shift 2
      ;;
    --kernel|-k)
      KERNEL="$2"
      shift 2
      ;;
    --initrd|-i)
      INITRD="$2"
      shift 2
      ;;
    --stdio)
      SERIAL_MODE="stdio"
      shift
      ;;
    --port|-p)
      SERIAL_PORT="$2"
      shift 2
      ;;
    --display)
      DISPLAY_MODE="$2"
      shift 2
      ;;
    --daemon)
      DAEMON=1
      shift
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    --cmdline)
      EXTRA_CMDLINE="$2"
      shift 2
      ;;
    --help|-h)
      cat <<EOF
Usage: $0 [OPTIONS]

Options:
  --machine, -m <name>    QEMU machine (vexpress-a9 or realview-pb-a8) [default: vexpress-a9]
  --ram, -r <size>        RAM allocation (default: 512M)
  --disk, -d <path>       Path to sparse disk raw image [default: build/images/ibox_disk.raw]
  --kernel, -k <path>     Path to kernel zImage [default: build/images/zImage]
  --initrd, -i <path>     Path to ramdisk [default: build/images/ramdisk.cpio.gz]
  --stdio                 Redirect UART0 serial to stdio (default: TCP port 31550)
  --port, -p <port>       TCP port for serial server [default: 31550]
  --display <mode>        QEMU display mode (none, cocoa, default) [default: none]
  --daemon                Run QEMU in background
  --dry-run               Print QEMU command line and exit
  --cmdline <str>         Append arguments to kernel command line
  --help, -h              Show this help
EOF
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

# Resolve QEMU binary
QEMU_BIN="${QEMU_BIN:-}"
if [[ -z "${QEMU_BIN}" ]]; then
  if command -v qemu-system-arm >/dev/null 2>&1; then
    QEMU_BIN="$(command -v qemu-system-arm)"
  elif [[ -x "/opt/homebrew/bin/qemu-system-arm" ]]; then
    QEMU_BIN="/opt/homebrew/bin/qemu-system-arm"
  else
    echo "Error: qemu-system-arm not found in PATH or /opt/homebrew/bin" >&2
    exit 1
  fi
fi

# Set CPU according to machine
if [[ "${MACHINE}" == "vexpress-a9" ]]; then
  CPU="cortex-a9"
elif [[ "${MACHINE}" == "realview-pb-a8" ]]; then
  CPU="cortex-a8"
fi

# Serial configuration
if [[ "${SERIAL_MODE}" == "stdio" ]]; then
  SERIAL_ARG="-serial stdio"
else
  SERIAL_ARG="-serial tcp:127.0.0.1:${SERIAL_PORT},server,nowait"
fi

# Kernel command line
CMDLINE="console=ttyAMA0,115200 androidboot.hardware=ibox init=/init"
if [[ -n "${EXTRA_CMDLINE}" ]]; then
  CMDLINE="${CMDLINE} ${EXTRA_CMDLINE}"
fi

# Build arguments array
QEMU_ARGS=(
  "${QEMU_BIN}"
  -M "${MACHINE}"
  -m "${RAM}"
)

if [[ -n "${CPU}" ]]; then
  QEMU_ARGS+=(-cpu "${CPU}")
fi

# Add kernel and initrd if specified and existing (or dry-run)
if [[ -n "${KERNEL}" ]]; then
  QEMU_ARGS+=(-kernel "${KERNEL}")
fi

if [[ -n "${INITRD}" ]]; then
  QEMU_ARGS+=(-initrd "${INITRD}")
fi

QEMU_ARGS+=(
  -append "${CMDLINE}"
  -drive "file=${DISK_IMAGE},format=raw,if=sd"
  ${SERIAL_ARG}
  -net "nic,model=lan9118,macaddr=00:11:20:00:00:01"
  -net "user,hostfwd=tcp::31594-:31594,hostfwd=tcp::5555-:5555,hostfwd=tcp::5299-:5299"
  -display "${DISPLAY_MODE}"
)

if [[ "${DRY_RUN}" -eq 1 ]]; then
  echo "QEMU command:"
  echo "${QEMU_ARGS[*]}"
  exit 0
fi

# Pre-flight check for disk image
if [[ ! -f "${DISK_IMAGE}" ]]; then
  echo "Warning: Disk image ${DISK_IMAGE} not found. Generate it with:"
  echo "  python3 emulator/ibox/mkdisk.py create"
fi

mkdir -p "${ROOT_DIR}/run"

if [[ "${DAEMON}" -eq 1 ]]; then
  PID_FILE="${ROOT_DIR}/run/ibox_qemu.pid"
  LOG_FILE="${ROOT_DIR}/run/ibox_qemu.log"
  echo "Launching QEMU ARM in background (logs: ${LOG_FILE})..."
  "${QEMU_ARGS[@]}" > "${LOG_FILE}" 2>&1 &
  echo $! > "${PID_FILE}"
  echo "QEMU started with PID $(cat "${PID_FILE}")"
else
  echo "Starting QEMU ARM (${MACHINE}, ${RAM} RAM)..."
  if [[ "${SERIAL_MODE}" != "stdio" ]]; then
    echo "UART0 serial console listening on tcp:127.0.0.1:${SERIAL_PORT}"
    echo "Connect with: nc 127.0.0.1 ${SERIAL_PORT}"
  fi
  exec "${QEMU_ARGS[@]}"
fi
