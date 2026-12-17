#!/usr/bin/env python3
"""media.py - the emulator's SD-card slot and USB ports (used by g80emu sd/usb/fatimg).

  media.py status                        Show the emulator's slots (SD, USB console/rear)
  media.py sd insert <dir|img> [--gap s] Hot-insert a card into the SD slot (a folder becomes a FAT32 image)
  media.py sd eject                      Hot-eject the SD card
  media.py usb plug [--rear] <dir|img>   Hot-plug a USB stick
  media.py usb unplug [--rear]           Hot-unplug a USB stick
  media.py fatimg <dir> <out.img>        Build a FAT32 disk image from a folder
"""

import argparse
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
import xml.etree.ElementTree as ET


DEFAULT_WORK_DIR = os.environ.get("G80_EMU_DIR", os.path.expanduser("~/Downloads/NaU/g80_emu"))
DEFAULT_RUN_DIR = os.path.join(DEFAULT_WORK_DIR, "run")



def format_size(bytes_val):
    if bytes_val < 1024:
        return f"{bytes_val} B"
    elif bytes_val < 1024 * 1024:
        return f"{bytes_val / 1024:.1f} KB"
    elif bytes_val < 1024 * 1024 * 1024:
        return f"{bytes_val / (1024 * 1024):.1f} MB"
    else:
        return f"{bytes_val / (1024 * 1024 * 1024):.2f} GB"


def get_dir_size_and_count(path):
    total_size = 0
    file_count = 0
    if not os.path.exists(path):
        return 0, 0
    for root, dirs, files in os.walk(path):
        for f in files:
            fp = os.path.join(root, f)
            if not os.path.islink(fp) and os.path.exists(fp):
                total_size += os.path.getsize(fp)
            file_count += 1
    return total_size, file_count


def make_fat32_image(source_dir, output_img, size_mb=None, label="G80EMU"):
    """Format a standard FAT32 disk image with MBR partition table from source folder."""
    if not os.path.isdir(source_dir):
        raise ValueError(f"Source is not a directory: {source_dir}")

    if not size_mb:
        needed = int(get_dir_size_and_count(source_dir)[0] * 1.25 / (1024 * 1024)) + 32
        # Magic card: `unmagic` re-inflates the root IBOX.tar from g80mod/oem_stock/, so the
        # image must hold both copies at once (findings.md F3; same rule as g80emu's as_img).
        oem_stock = os.path.join(source_dir, "g80mod", "oem_stock")
        if os.path.isfile(os.path.join(oem_stock, "IBOX.tar")):
            needed += int(get_dir_size_and_count(oem_stock)[0] / (1024 * 1024)) + 16
        p = 256
        while p < needed:
            p *= 2
        size_mb = p

    os.makedirs(os.path.dirname(os.path.abspath(output_img)), exist_ok=True)
    if os.path.exists(output_img):
        os.unlink(output_img)

    # 1. Create sparse image file
    with open(output_img, "wb") as f:
        f.seek(size_mb * 1024 * 1024 - 1)
        f.write(b"\x00")

    # 2. Write MBR with partition 1 starting at offset 2048 sectors (1MB)
    mbr = bytearray(512)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x0C, b"\xfe\xff\xff", 2048, size_mb * 2048 - 2048)
    mbr[510:512] = b"\x55\xaa"
    with open(output_img, "r+b") as f:
        f.seek(0)
        f.write(mbr)

    # 3. Format partition with mformat
    part_target = f"{output_img}@@1M"
    mformat_cmd = ["mformat", "-i", part_target, "-F", "-v", label, "::"]
    res = subprocess.run(mformat_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"mformat failed: {res.stderr or res.stdout}")

    # 4. Copy directory contents including hidden dotfiles using mcopy
    entries = [os.path.join(source_dir, f) for f in os.listdir(source_dir)]
    if entries:
        mcopy_cmd = ["mcopy", "-s", "-i", part_target] + entries + ["::"]
        res = subprocess.run(mcopy_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"mcopy failed: {res.stderr or res.stdout}")

    return output_img


class QEMUClient:
    """Helper to communicate with QEMU monitor and QMP."""
    def __init__(self, mon_port=4556, qmp_port=4563):
        self.mon_port = mon_port
        self.qmp_port = qmp_port

    def mon_cmd(self, command, timeout=3.0):
        try:
            with socket.create_connection(("127.0.0.1", self.mon_port), timeout=timeout) as s:
                s.settimeout(timeout)
                # Wait for initial prompt
                buf = b""
                while b"(qemu)" not in buf:
                    chunk = s.recv(4096)
                    if not chunk:
                        break
                    buf += chunk

                output_lines = []
                for line in command.strip().splitlines():
                    line = line.strip()
                    if not line:
                        continue
                    s.sendall(line.encode() + b"\n")
                    line_buf = b""
                    while b"(qemu)" not in line_buf:
                        chunk = s.recv(4096)
                        if not chunk:
                            break
                        line_buf += chunk
                    output_lines.append(line_buf.decode(errors="replace"))
                return "\n".join(output_lines)
        except Exception as e:
            raise RuntimeError(f"QEMU Monitor error ({self.mon_port}): {e}")

    def qmp_cmd(self, execute, **args):
        try:
            with socket.create_connection(("127.0.0.1", self.qmp_port), timeout=3.0) as s:
                s.settimeout(3.0)
                # Greeting
                buf = b""
                while b"\n" not in buf:
                    buf += s.recv(4096)
                s.sendall(b'{"execute":"qmp_capabilities"}\n')
                buf = b""
                while b"\n" not in buf:
                    buf += s.recv(4096)
                msg = {"execute": execute}
                if args:
                    msg["arguments"] = args
                s.sendall(json.dumps(msg).encode() + b"\n")
                buf = b""
                while True:
                    line = s.recv(16384)
                    if not line:
                        break
                    buf += line
                    if b"\n" in buf:
                        for l in buf.splitlines():
                            try:
                                parsed = json.loads(l)
                                if "return" in parsed:
                                    return parsed["return"]
                                if "error" in parsed:
                                    raise RuntimeError(parsed["error"].get("desc", parsed["error"]))
                            except ValueError:
                                continue
        except Exception as e:
            raise RuntimeError(f"QMP error ({self.qmp_port}): {e}")


def _populate_slot(slot_dict, dev, fname, size):
    slot_dict["path"] = fname
    bname = os.path.basename(fname)
    slot_dict["filename"] = bname
    slot_dict["size"] = size
    slot_dict["size_str"] = format_size(size)
    slot_dict["label"] = bname

def get_emulator_status(mon_port=4556, qmp_port=4563, run_dir=DEFAULT_RUN_DIR, qmp_client=None):
    qc = QEMUClient(mon_port, qmp_port)
    res = {
        "connected": False,
        "vm_running": False,
        "vm_name": None,
        "sd": {
            "device": "sdcard0",
            "inserted": False,
            "path": None,
            "filename": None,
            "label": None,
            "size": 0,
            "size_str": "0 B",
            "image_id": None,
        },
        "usb_console": {
            "plugged": False,
            "device_id": None,
            "drive_id": None,
            "path": None,
            "filename": None,
            "label": None,
            "size": 0,
            "size_str": "0 B",
            "port": "console (1-1)",
            "image_id": None,
        },
        "usb_rear": {
            "plugged": False,
            "device_id": None,
            "drive_id": None,
            "path": None,
            "filename": None,
            "label": None,
            "size": 0,
            "size_str": "0 B",
            "port": "rear (2-1)",
            "image_id": None,
        }
    }

    # Check pidfile
    pid_file = os.path.join(run_dir, "qemu.pid")
    name_file = os.path.join(run_dir, "name")
    if os.path.isfile(pid_file):
        try:
            pid = int(open(pid_file).read().strip())
            # Check if process is alive
            os.kill(pid, 0)
            res["vm_running"] = True
            if os.path.isfile(name_file):
                res["vm_name"] = open(name_file).read().strip()
        except Exception:
            pass

    # Query block devices via QMP first
    blocks = None
    if qmp_client is not None:
        try:
            blocks = qmp_client.cmd("query-block")
            res["connected"] = True
        except Exception:
            blocks = None

    if blocks is None:
        try:
            blocks = qc.qmp_cmd("query-block")
            res["connected"] = True
        except Exception:
            blocks = None

    if blocks:
        for b in blocks:
            dev = b.get("device", "")
            qdev = b.get("qdev", "")
            inserted = b.get("inserted")

            # Check SD card
            if dev == "sdcard0" and inserted:
                res["sd"]["inserted"] = True
                fname = inserted.get("file", "")
                sz = inserted.get("image", {}).get("virtual-size", 0)
                _populate_slot(res["sd"], dev, fname, sz)

            # Check USB devices (usbhot0, stick0, usb0, usbhot_rear0, etc.)
            if ("usbhot" in dev or "usb" in dev or "stick" in qdev) and inserted:
                target_slot = "usb_rear" if ("rear" in dev or "rear" in qdev) else "usb_console"
                res[target_slot]["plugged"] = True
                res[target_slot]["drive_id"] = dev
                res[target_slot]["device_id"] = qdev
                fname = inserted.get("file", "")
                sz = inserted.get("image", {}).get("virtual-size", 0)
                _populate_slot(res[target_slot], dev, fname, sz)
    else:
        # Fallback to monitor: info block
        try:
            out = qc.mon_cmd("info block")
            res["connected"] = True
            for line in out.splitlines():
                line = line.strip()
                m = re.match(r"^(\S+?)(?:\s+\([^)]+\))?:\s+(.+)$", line)
                if not m:
                    continue
                dev, rest = m.group(1), m.group(2)
                if "[not inserted]" in rest:
                    continue
                path_match = re.match(r"^([^(]+?)(?:\s+\(\w+\))?$", rest)
                fname = path_match.group(1).strip() if path_match else rest.strip()
                sz = os.path.getsize(fname) if os.path.isfile(fname) else 0

                if dev == "sdcard0":
                    res["sd"]["inserted"] = True
                    _populate_slot(res["sd"], dev, fname, sz)
                elif "usbhot" in dev or "usb" in dev or "stick" in dev:
                    target_slot = "usb_rear" if "rear" in dev else "usb_console"
                    res[target_slot]["plugged"] = True
                    res[target_slot]["drive_id"] = dev
                    _populate_slot(res[target_slot], dev, fname, sz)
        except Exception:
            pass

    return res


def resolve_image_source(source_or_id, run_dir=DEFAULT_RUN_DIR, default_name="sd"):
    """Resolve a folder path or a raw .img file into an absolute raw .img path."""
    os.makedirs(run_dir, exist_ok=True)
    # Check if it is a directory path
    if os.path.isdir(source_or_id):
        tag = os.path.basename(os.path.normpath(source_or_id))
        out_img = os.path.join(run_dir, f"{tag}.img")
        make_fat32_image(source_or_id, out_img, label="G80EMU")
        return out_img, tag

    # Check if it is already a file
    if os.path.isfile(source_or_id):
        return os.path.abspath(source_or_id), os.path.basename(source_or_id)

    raise ValueError(f"Could not resolve image source: {source_or_id}")


# Seconds the slot stays empty between pulling the old card and inserting the new one.
# The guest must see the removal before the next card arrives: QEMU's sdhci raises CARD_REMOVE
# on eject, and the guest's card tasklet aborts the in-flight request only if the slot is still
# empty when it runs. The old 0.1 s gap swapped the medium under a live read: four 10 s
# "Timeout waiting for hardware interrupt" register dumps, then the new card enumerated as
# mmcblk1 (mmcblk0 still held by the stale /navi mount), a name the factory 20-sdcard.rules
# never mounts on the car (findings.md F12). On the bench the removal is handled in < 1 s.
SD_SWAP_GAP = float(os.environ.get("G80_SD_SWAP_GAP", "3"))


def _sd_inserted_file(qc):
    """File currently in sdcard0, '' if the slot is empty.

    Asked over the HMP monitor, not QMP: QEMU serves one QMP client at a time and
    `g80emu web` keeps a persistent QMP connection, so a second QMP client would hang.
    """
    out = qc.mon_cmd("info block sdcard0")
    for line in out.splitlines():
        # "sdcard0 (#block573): /path/card.img (raw)"  |  "sdcard0: [not inserted]"
        m = re.match(r"^sdcard0(?:\s+\(#block\d+\))?:\s+(.*)$", line.strip())
        if m:
            rest = m.group(1).strip()
            if rest.startswith("[not inserted]"):
                return ""
            return re.sub(r"\s+\(\w+\)$", "", rest)
    raise RuntimeError(f"no sdcard0 drive in 'info block' (was the VM started by g80emu run?): {out.strip()[-200:]}")


def insert_sd(source, mon_port=4556, qmp_port=4563, run_dir=DEFAULT_RUN_DIR, gap=None):
    """Swap the SD card like a person would: pull, wait, insert; verify QEMU took the new file."""
    qc = QEMUClient(mon_port, qmp_port)
    gap = SD_SWAP_GAP if gap is None else gap
    if not os.path.exists(source):
        raise ValueError(f"Could not resolve image source: {source}")

    # 1. Pull the current card first. The image for a directory is rebuilt in run_dir below and
    #    may be the very file QEMU has open (same name), so never rewrite it under the guest.
    pulled_at = None
    if _sd_inserted_file(qc):
        out = qc.mon_cmd("eject -f sdcard0")
        if "rror" in out:
            raise RuntimeError(f"eject failed: {out.strip()}")
        pulled_at = time.time()

    # 2. Build/resolve the new image (counts toward the gap).
    img_path, label = resolve_image_source(source, run_dir, "sd")

    # 3. Leave the slot empty long enough for the guest to process the removal.
    if pulled_at is not None:
        remaining = gap - (time.time() - pulled_at)
        if remaining > 0:
            time.sleep(remaining)

    # 4. Insert, and check the monitor really did (HMP reports errors only as text).
    out = qc.mon_cmd(f'change sdcard0 "{img_path}" raw')
    now = _sd_inserted_file(qc)
    if os.path.realpath(now or "") != os.path.realpath(img_path):
        raise RuntimeError(f"SD insert did not take (slot has {now or 'nothing'}): {out.strip()}")

    return {
        "ok": True,
        "slot": "sd",
        "path": img_path,
        "label": label,
        "monitor_output": out.strip()
    }


def eject_sd(mon_port=4556, qmp_port=4563):
    qc = QEMUClient(mon_port, qmp_port)
    out = qc.mon_cmd("eject -f sdcard0")
    return {
        "ok": True,
        "slot": "sd",
        "monitor_output": out.strip()
    }


def plug_usb(source, port="console", mon_port=4556, qmp_port=4563, run_dir=DEFAULT_RUN_DIR):
    qc = QEMUClient(mon_port, qmp_port)
    tag = "usbhot_rear" if port == "rear" else "usbhot"
    bus = "ehci_rear.0" if port == "rear" else "ehci.0"
    drive_id = f"{tag}0"
    device_id = f"stickhot_rear0" if port == "rear" else "stickhot0"

    img_path, label = resolve_image_source(source, run_dir, tag)

    # Remove any existing device on this port first
    targets_to_del = [device_id, "stick_rear0"] if port == "rear" else [device_id, "stick0"]
    del_cmds = "\n".join(f"device_del {d}" for d in targets_to_del)
    try:
        qc.mon_cmd(del_cmds)
    except Exception:
        pass

    time.sleep(0.1)

    # Add drive and device
    cmd1 = f"drive_add 0 if=none,id={drive_id},file={img_path},format=raw"
    cmd2 = f"device_add usb-storage,bus={bus},port=1,id={device_id},drive={drive_id}"
    out1 = qc.mon_cmd(cmd1)
    time.sleep(0.05)
    out2 = qc.mon_cmd(cmd2)

    return {
        "ok": True,
        "slot": f"usb_{port}",
        "path": img_path,
        "label": label,
        "port": port,
        "monitor_output": f"{out1}\n{out2}"
    }


def unplug_usb(port="console", mon_port=4556, qmp_port=4563):
    qc = QEMUClient(mon_port, qmp_port)
    device_ids = ["stickhot_rear0", "stick_rear0"] if port == "rear" else ["stickhot0", "stick0"]

    outs = []
    for d in device_ids:
        try:
            outs.append(qc.mon_cmd(f"device_del {d}"))
        except Exception:
            pass
    return {
        "ok": True,
        "slot": f"usb_{port}",
        "monitor_output": " ".join(outs).strip()
    }



def main():
    opts = argparse.ArgumentParser(add_help=False)
    opts.add_argument("--qmp", type=int, default=4563, help="QMP port (default 4563)")
    opts.add_argument("--mon", type=int, default=4556, help="QEMU monitor port (default 4556)")
    opts.add_argument("--run-dir", default=DEFAULT_RUN_DIR, help="QEMU run directory")

    parser = argparse.ArgumentParser(description=__doc__, parents=[opts], formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd")

    # status
    p_status = sub.add_parser("status", parents=[opts], help="Show live emulator media slots")

    # sd
    p_sd = sub.add_parser("sd", parents=[opts], help="Manage SD card slot")
    p_sd_sub = p_sd.add_subparsers(dest="sd_action")
    p_sd_ins = p_sd_sub.add_parser("insert", parents=[opts], help="Insert card")
    p_sd_ins.add_argument("source", help="directory or .img file")
    p_sd_ins.add_argument("--gap", type=float, default=None,
                          help=f"seconds the slot stays empty between pull and insert (default {SD_SWAP_GAP:g}, env G80_SD_SWAP_GAP)")
    p_sd_sub.add_parser("eject", parents=[opts], help="Eject card")
    p_sd_sub.add_parser("status", parents=[opts], help="Show SD slot status")

    # usb
    p_usb = sub.add_parser("usb", parents=[opts], help="Manage USB ports")
    p_usb_sub = p_usb.add_subparsers(dest="usb_action")
    p_usb_plug = p_usb_sub.add_parser("plug", parents=[opts], help="Plug USB stick")
    p_usb_plug.add_argument("source", help="directory or .img file")
    p_usb_plug.add_argument("--rear", action="store_true", help="Use rear port instead of console")
    p_usb_unp = p_usb_sub.add_parser("unplug", parents=[opts], help="Unplug USB stick")
    p_usb_unp.add_argument("--rear", action="store_true", help="Unplug rear port")

    # fatimg
    p_fat = sub.add_parser("fatimg", help="Build raw FAT32 image from directory")
    p_fat.add_argument("dir", help="Source directory")
    p_fat.add_argument("out", help="Output .img file")
    p_fat.add_argument("--mb", type=int, default=None, help="Image size in MB")

    args = parser.parse_args()

    if args.cmd == "status":
        st = get_emulator_status(args.mon, args.qmp, run_dir=args.run_dir)
        print("G80 Emulator Drive Bays:")
        print(f"  VM State: {'RUNNING' if st['vm_running'] else 'STOPPED'} (QMP: {'OK' if st['connected'] else 'UNREACHABLE'})")
        sd = st["sd"]
        print(f"  SD Slot (sdcard0): {'INSERTED' if sd['inserted'] else 'EMPTY'}")
        if sd["inserted"]:
            print(f"    Label: {sd['label']}")
            print(f"    Path:  {sd['path']} ({sd['size_str']})")
        uc = st["usb_console"]
        print(f"  Front USB (1-1):   {'PLUGGED' if uc['plugged'] else 'UNPLUGGED'}")
        if uc["plugged"]:
            print(f"    Label: {uc['label']}")
            print(f"    Path:  {uc['path']} ({uc['size_str']})")
        ur = st["usb_rear"]
        print(f"  Rear USB (2-1):    {'PLUGGED' if ur['plugged'] else 'UNPLUGGED'}")
        if ur["plugged"]:
            print(f"    Label: {ur['label']}")
            print(f"    Path:  {ur['path']} ({ur['size_str']})")

    elif args.cmd == "sd":
        if args.sd_action == "insert":
            try:
                res = insert_sd(args.source, mon_port=args.mon, qmp_port=args.qmp, run_dir=args.run_dir,
                                gap=args.gap)
            except (RuntimeError, ValueError) as e:
                sys.exit(f"[!] SD insert failed: {e}")
            print(f"[+] SD card inserted: {res['label']} -> {res['path']}")
        elif args.sd_action == "eject":
            res = eject_sd(mon_port=args.mon, qmp_port=args.qmp)
            print("[+] SD card ejected")
        elif args.sd_action == "status":
            st = get_emulator_status(args.mon, args.qmp, run_dir=args.run_dir)
            sd = st["sd"]
            print(f"SD Slot (sdcard0): {'INSERTED' if sd['inserted'] else 'EMPTY'}")
            if sd["inserted"]:
                print(f"  Label: {sd['label']}")
                print(f"  Path:  {sd['path']} ({sd['size_str']})")
        else:
            p_sd.print_help()

    elif args.cmd == "usb":
        port = "rear" if args.rear else "console"
        if args.usb_action == "plug":
            res = plug_usb(args.source, port=port, mon_port=args.mon, qmp_port=args.qmp, run_dir=args.run_dir)
            print(f"[+] USB drive plugged ({port}): {res['label']} -> {res['path']}")
        elif args.usb_action == "unplug":
            res = unplug_usb(port=port, mon_port=args.mon, qmp_port=args.qmp)
            print(f"[+] USB drive unplugged ({port})")
        else:
            p_usb.print_help()

    elif args.cmd == "fatimg":
        out = make_fat32_image(args.dir, args.out, size_mb=args.mb)
        print(f"[+] Built FAT32 image: {out}")

    else:
        parser.print_help()


if __name__ == "__main__":
    main()
