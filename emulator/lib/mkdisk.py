#!/usr/bin/env python3
"""Partition-table writer for the G80 emulator base disk.

Reproduces the head unit's SSD layout:
  * Primary partitions 1-4 are copied from the factory MBR backup
    (boot/extlinux/mbr.bak): sda1 starts at LBA 1, exactly as on the car.
  * Logical partitions 5-13 use the sizes hard-coded in the factory
    installer (/usr/sbin/installer-shell, "BLOCK for MB" table).

Subcommands
  layout                 print "<part> <start_bytes> <size_bytes> <role>" lines
  size                   print the virtual disk size in bytes
  write   <disk.img>     write MBR + EBR chain into an existing (sparse) image
  copy    <fs.img> <disk.img> <part>  copy a filesystem image into a partition
                         (all-zero 1 MiB chunks are skipped to keep it sparse)
  mkswap  <disk.img> <part>  write a Linux swap v1 header into a partition

Standard library only. Run with `python3 -I`.
"""
import struct
import sys
import uuid

SECTOR = 512

# (partition, start LBA, sectors, type, role)  -- from mbr.bak
PRIMARY = [
    (1, 1, 417685, 0x83, "boot"),
    (2, 417686, 6297478, 0x83, "rootfs"),
    (3, 6715164, 2104514, 0x82, "swap"),
]
EXTENDED_START = 8819678
EXTENDED_SECTORS = 111976226

# (partition, size in 1 KiB blocks, role) -- from installer-shell
LOGICAL = [
    (5, 208844, "swboot"),       # A/B spare boot (USB upgrade)
    (6, 3148740, "swrootfs"),    # A/B spare rootfs (USB upgrade)
    (7, 1574369, "rw_data"),
    (8, 1052257, "log_data"),
    (9, 104422, "backup"),
    (10, 30411044, "usr_data"),
    (11, 4200997, "vr"),
    (12, 4200997, "gracenote"),
    (13, 5245222, "common_data"),
]
EBR_GAP = 2048  # sectors between each EBR and its logical partition


def logical_layout():
    """Return [(part, ebr_lba, start_lba, sectors, role)]."""
    out = []
    ebr = EXTENDED_START
    for part, kblocks, role in LOGICAL:
        sectors = kblocks * 2
        start = ebr + EBR_GAP
        out.append((part, ebr, start, sectors, role))
        ebr = start + sectors
    end = out[-1][2] + out[-1][3]
    if end > EXTENDED_START + EXTENDED_SECTORS:
        raise SystemExit("logical partitions overflow the extended partition")
    return out


def disk_sectors():
    return EXTENDED_START + EXTENDED_SECTORS


def entry(boot, ptype, lba, sectors):
    # CHS fields set to the LBA-only marker (0xFE,0xFF,0xFF).
    chs = b"\xfe\xff\xff"
    return struct.pack("<B3sB3sII", 0x80 if boot else 0, chs, ptype, chs, lba, sectors)


def write_table(path):
    with open(path, "r+b") as f:
        mbr = bytearray(SECTOR)
        for i, (part, lba, n, ptype, _role) in enumerate(PRIMARY):
            mbr[446 + 16 * i: 462 + 16 * i] = entry(part == 1, ptype, lba, n)
        mbr[446 + 48: 462 + 48] = entry(False, 0x05, EXTENDED_START, EXTENDED_SECTORS)
        mbr[510:512] = b"\x55\xaa"
        f.seek(0)
        f.write(mbr)

        logicals = logical_layout()
        for idx, (part, ebr, start, n, _role) in enumerate(logicals):
            rec = bytearray(SECTOR)
            # entry 1: the logical partition, relative to this EBR
            rec[446:462] = entry(False, 0x83, start - ebr, n)
            # entry 2: link to next EBR, relative to the extended partition start
            if idx + 1 < len(logicals):
                nxt = logicals[idx + 1]
                nxt_ebr = nxt[1]
                nxt_size = (nxt[2] + nxt[3]) - nxt_ebr
                rec[462:478] = entry(False, 0x05, nxt_ebr - EXTENDED_START, nxt_size)
            rec[510:512] = b"\x55\xaa"
            f.seek(ebr * SECTOR)
            f.write(rec)


def all_parts():
    rows = [(p, lba, n, role) for p, lba, n, _t, role in PRIMARY]
    rows += [(p, start, n, role) for p, _e, start, n, role in logical_layout()]
    return rows


def mkswap(path, part):
    for p, lba, n, _role in all_parts():
        if p == part:
            break
    else:
        raise SystemExit(f"no partition {part}")
    page = 4096
    pages = (n * SECTOR) // page
    hdr = bytearray(page)
    # union swap_header.info starts at offset 1024
    struct.pack_into("<II I", hdr, 1024, 1, pages - 1, 0)  # version, last_page, nr_badpages
    hdr[1024 + 12: 1024 + 28] = uuid.uuid4().bytes
    hdr[1024 + 28: 1024 + 44] = b"g80emu-swap".ljust(16, b"\0")
    hdr[page - 10:page] = b"SWAPSPACE2"
    with open(path, "r+b") as f:
        f.seek(lba * SECTOR)
        f.write(hdr)


def copy_sparse(src, disk, part):
    """Copy a filesystem image into a partition, skipping all-zero chunks."""
    for p, lba, n, _role in all_parts():
        if p == part:
            break
    else:
        raise SystemExit(f"no partition {part}")
    limit = n * SECTOR
    chunk = 1 << 20
    zero = bytes(chunk)
    written = 0
    with open(src, "rb") as fi, open(disk, "r+b") as fo:
        fi.seek(0, 2)
        if fi.tell() > limit:
            raise SystemExit(f"{src} ({fi.tell()} B) does not fit partition {part} ({limit} B)")
        fi.seek(0)
        pos = lba * SECTOR
        while True:
            data = fi.read(chunk)
            if not data:
                break
            if data != zero[: len(data)]:
                fo.seek(pos)
                fo.write(data)
                written += len(data)
            pos += len(data)
    print(f"  partition {part}: {written >> 20} MiB of data written")


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    cmd = argv[1]
    if cmd == "copy":
        copy_sparse(argv[2], argv[3], int(argv[4]))
        return
    if cmd == "layout":
        for p, lba, n, role in all_parts():
            print(p, lba * SECTOR, n * SECTOR, role)
    elif cmd == "size":
        print(disk_sectors() * SECTOR)
    elif cmd == "write":
        write_table(argv[2])
    elif cmd == "mkswap":
        mkswap(argv[2], int(argv[3]))
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv)
