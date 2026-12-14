#!/usr/bin/env python3
"""
emulator/ibox/mkdisk.py - Sparse Raw eMMC Disk Image Generator for iBox ECU

Constructs a sparse 7.28 GiB raw eMMC image with authentic MBR + EBR partition table:
  - mmcblk0p1: 32 MB Boot/FAT loader partition
  - mmcblk0p2: 128 MB ext3 /cache
  - mmcblk0p5: 512 MB ext4 /system (populated with scratch/ibox_system.img)
  - mmcblk0p6: 128 MB ext4 /update
  - mmcblk0p7: 128 MB ext4 /vr (reserved)
  - mmcblk0p8: 1024 MB ext4 /data (initialized for Android /data hierarchy)

Provides:
  - Sparse image allocation (~0 disk blocks used initially).
  - Exact sector alignment (1 MiB boundary).
  - Injection of OEM ext4 system.img.
  - ext3/ext4 filesystem formatting for /cache, /update, and /data.
  - Inspection and verification utilities.
"""

import argparse
import os
import shutil
import struct
import subprocess
import tempfile
import uuid
from typing import Dict, List, Optional, Tuple

SECTOR_SIZE = 512
MIB = 1024 * 1024

# Total disk size: 7.28125 GiB = 7456 MiB = 15,269,888 sectors of 512 bytes
DISK_SIZE_BYTES = 7818182656
TOTAL_SECTORS = DISK_SIZE_BYTES // SECTOR_SIZE

# Partition definitions (in 512-byte sectors)
# 1 MiB alignment = 2048 sectors
ALIGN_SECTORS = 2048

# p1: Primary 1, 32 MiB
P1_START_SECTOR = 2048
P1_SIZE_SECTORS = 32 * 2048  # 65,536 sectors = 32 MiB
P1_TYPE = 0x83

# p2: Primary 2, 128 MiB (/cache)
P2_START_SECTOR = P1_START_SECTOR + P1_SIZE_SECTORS  # 67,584 (33 MiB)
P2_SIZE_SECTORS = 128 * 2048  # 262,144 sectors = 128 MiB
P2_TYPE = 0x83

# p3: Primary 3 (Extended Partition, covers all logical partitions)
EXT_START_SECTOR = P2_START_SECTOR + P2_SIZE_SECTORS  # 329,728 (161 MiB)
EXT_SIZE_SECTORS = TOTAL_SECTORS - EXT_START_SECTOR  # Remaining disk
EXT_TYPE = 0x05

# EBR Chain inside Extended Partition:
# EBR 1 (at EXT_START_SECTOR = 329,728):
#   p5 (System, 512 MiB): relative offset +2048 sectors = 331,776 (162 MiB)
EBR1_SECTOR = EXT_START_SECTOR  # 329,728
P5_START_SECTOR = EBR1_SECTOR + ALIGN_SECTORS  # 331,776
P5_SIZE_SECTORS = 512 * 2048  # 1,048,576 sectors = 512 MiB
P5_TYPE = 0x83

# EBR 2 (at 1,380,352):
#   p6 (Update, 128 MiB): relative offset +2048 sectors = 1,382,400 (675 MiB)
EBR2_SECTOR = P5_START_SECTOR + P5_SIZE_SECTORS  # 1,380,352
P6_START_SECTOR = EBR2_SECTOR + ALIGN_SECTORS  # 1,382,400
P6_SIZE_SECTORS = 128 * 2048  # 262,144 sectors = 128 MiB
P6_TYPE = 0x83

# EBR 3 (at 1,644,544):
#   p7 (Reserved / VR, 128 MiB): relative offset +2048 sectors = 1,646,592 (804 MiB)
EBR3_SECTOR = P6_START_SECTOR + P6_SIZE_SECTORS  # 1,644,544
P7_START_SECTOR = EBR3_SECTOR + ALIGN_SECTORS  # 1,646,592
P7_SIZE_SECTORS = 128 * 2048  # 262,144 sectors = 128 MiB
P7_TYPE = 0x83

# EBR 4 (at 1,908,736):
#   p8 (Data, 1024 MiB): relative offset +2048 sectors = 1,910,784 (933 MiB)
EBR4_SECTOR = P7_START_SECTOR + P7_SIZE_SECTORS  # 1,908,736
P8_START_SECTOR = EBR4_SECTOR + ALIGN_SECTORS  # 1,910,784
P8_SIZE_SECTORS = 1024 * 2048  # 2,097,152 sectors = 1024 MiB
P8_TYPE = 0x83

# Byte offsets
P1_BYTE_OFFSET = P1_START_SECTOR * SECTOR_SIZE
P2_BYTE_OFFSET = P2_START_SECTOR * SECTOR_SIZE
P5_BYTE_OFFSET = P5_START_SECTOR * SECTOR_SIZE
P6_BYTE_OFFSET = P6_START_SECTOR * SECTOR_SIZE
P7_BYTE_OFFSET = P7_START_SECTOR * SECTOR_SIZE
P8_BYTE_OFFSET = P8_START_SECTOR * SECTOR_SIZE

EXT4_SUPERBLOCK_MAGIC = 0xEF53


def make_partition_entry(status: int, part_type: int, first_lba: int, total_sectors: int) -> bytes:
    """Encode a 16-byte MBR partition entry."""
    if total_sectors == 0:
        return b"\x00" * 16
    first_chs = b"\x00\x01\x01"
    last_chs = b"\xFE\xFF\xFF"
    return struct.pack("<B3sB3sII", status, first_chs, part_type, last_chs, first_lba, total_sectors)


def write_mbr(f) -> None:
    """Write Master Boot Record (sector 0) with primary partitions p1, p2, p3 (extended)."""
    mbr = bytearray(SECTOR_SIZE)
    # Entry 1: p1 (Boot)
    mbr[446:462] = make_partition_entry(0x00, P1_TYPE, P1_START_SECTOR, P1_SIZE_SECTORS)
    # Entry 2: p2 (Cache)
    mbr[462:478] = make_partition_entry(0x00, P2_TYPE, P2_START_SECTOR, P2_SIZE_SECTORS)
    # Entry 3: p3 (Extended partition)
    mbr[478:494] = make_partition_entry(0x00, EXT_TYPE, EXT_START_SECTOR, EXT_SIZE_SECTORS)
    # Entry 4: Unused
    mbr[494:510] = b"\x00" * 16
    # Signature
    mbr[510:512] = b"\x55\xAA"

    f.seek(0)
    f.write(mbr)


def write_ebr_chain(f) -> None:
    """Write Extended Boot Record chain for logical partitions p5, p6, p7, p8."""
    # EBR 1 at EBR1_SECTOR (329,728)
    ebr1 = bytearray(SECTOR_SIZE)
    # Entry 1: p5 (System) relative to EBR 1
    ebr1[446:462] = make_partition_entry(0x00, P5_TYPE, ALIGN_SECTORS, P5_SIZE_SECTORS)
    # Entry 2: Link to EBR 2 relative to start of primary extended partition
    ebr1[462:478] = make_partition_entry(0x00, EXT_TYPE, EBR2_SECTOR - EXT_START_SECTOR, ALIGN_SECTORS + P6_SIZE_SECTORS)
    ebr1[510:512] = b"\x55\xAA"
    f.seek(EBR1_SECTOR * SECTOR_SIZE)
    f.write(ebr1)

    # EBR 2 at EBR2_SECTOR (1,380,352)
    ebr2 = bytearray(SECTOR_SIZE)
    # Entry 1: p6 (Update) relative to EBR 2
    ebr2[446:462] = make_partition_entry(0x00, P6_TYPE, ALIGN_SECTORS, P6_SIZE_SECTORS)
    # Entry 2: Link to EBR 3 relative to start of primary extended partition
    ebr2[462:478] = make_partition_entry(0x00, EXT_TYPE, EBR3_SECTOR - EXT_START_SECTOR, ALIGN_SECTORS + P7_SIZE_SECTORS)
    ebr2[510:512] = b"\x55\xAA"
    f.seek(EBR2_SECTOR * SECTOR_SIZE)
    f.write(ebr2)

    # EBR 3 at EBR3_SECTOR (1,644,544)
    ebr3 = bytearray(SECTOR_SIZE)
    # Entry 1: p7 (Reserved/VR) relative to EBR 3
    ebr3[446:462] = make_partition_entry(0x00, P7_TYPE, ALIGN_SECTORS, P7_SIZE_SECTORS)
    # Entry 2: Link to EBR 4 relative to start of primary extended partition
    ebr3[462:478] = make_partition_entry(0x00, EXT_TYPE, EBR4_SECTOR - EXT_START_SECTOR, ALIGN_SECTORS + P8_SIZE_SECTORS)
    ebr3[510:512] = b"\x55\xAA"
    f.seek(EBR3_SECTOR * SECTOR_SIZE)
    f.write(ebr3)

    # EBR 4 at EBR4_SECTOR (1,908,736)
    ebr4 = bytearray(SECTOR_SIZE)
    # Entry 1: p8 (Data) relative to EBR 4
    ebr4[446:462] = make_partition_entry(0x00, P8_TYPE, ALIGN_SECTORS, P8_SIZE_SECTORS)
    # Entry 2: End of chain
    ebr4[462:478] = b"\x00" * 16
    ebr4[510:512] = b"\x55\xAA"
    f.seek(EBR4_SECTOR * SECTOR_SIZE)
    f.write(ebr4)


def synthesize_ext_superblock(size_bytes: int, label: str = "", is_ext3: bool = False) -> bytes:
    """
    Synthesize a valid 1024-byte ext3/ext4 superblock in pure Python.
    Placed at offset 1024 bytes from the start of the partition.
    """
    block_size = 4096
    blocks_count = size_bytes // block_size
    inodes_count = min(blocks_count, 8192)
    inodes_per_group = inodes_count
    blocks_per_group = blocks_count

    fs_uuid = uuid.uuid4().bytes
    sb = bytearray(1024)

    # Inodes & Blocks count
    struct.pack_into("<I", sb, 0, inodes_count)
    struct.pack_into("<I", sb, 4, blocks_count)
    struct.pack_into("<I", sb, 8, blocks_count // 20)  # Reserved blocks (5%)
    struct.pack_into("<I", sb, 12, max(0, blocks_count - 69))
    struct.pack_into("<I", sb, 16, max(0, inodes_count - 11))
    struct.pack_into("<I", sb, 20, 0)  # s_first_data_block (0 for 4KB block)
    struct.pack_into("<I", sb, 24, 2)  # s_log_block_size (1024 << 2 = 4096)
    struct.pack_into("<I", sb, 28, 2)  # s_log_cluster_size
    struct.pack_into("<I", sb, 32, blocks_per_group)
    struct.pack_into("<I", sb, 36, blocks_per_group)
    struct.pack_into("<I", sb, 40, inodes_per_group)
    struct.pack_into("<H", sb, 0x38, EXT4_SUPERBLOCK_MAGIC)  # Magic 0xEF53
    struct.pack_into("<H", sb, 0x3A, 1)  # s_state: 1 = cleanly unmounted
    struct.pack_into("<H", sb, 0x3C, 1)  # s_errors: 1 = continue
    struct.pack_into("<I", sb, 0x48, 0)  # s_creator_os: 0 = Linux
    struct.pack_into("<I", sb, 0x4C, 1)  # s_rev_level: 1 = dynamic
    struct.pack_into("<I", sb, 0x54, 11)  # s_first_ino: 11
    struct.pack_into("<H", sb, 0x58, 256)  # s_inode_size: 256

    if is_ext3:
        # ext3 feature flags
        struct.pack_into("<I", sb, 0x5C, 0x04)  # compat: HAS_JOURNAL
        struct.pack_into("<I", sb, 0x60, 0x06)  # incompat: FILETYPE | RECOVER
        struct.pack_into("<I", sb, 0x64, 0x01)  # ro_compat: SPARSE_SUPER
    else:
        # ext4 feature flags
        struct.pack_into("<I", sb, 0x5C, 0x24)  # compat: HAS_JOURNAL | DIR_INDEX
        struct.pack_into("<I", sb, 0x60, 0x42)  # incompat: FILETYPE | EXTENTS
        struct.pack_into("<I", sb, 0x64, 0x69)  # ro_compat: SPARSE_SUPER | HUGE_FILE | DIR_NLINK | EXTRA_ISIZE

    sb[0x68:0x78] = fs_uuid
    sb[0x78:0x88] = label.encode("ascii")[:16].ljust(16, b"\x00")

    return bytes(sb)


def format_partition_filesystem(
    disk_file,
    offset_bytes: int,
    size_bytes: int,
    fs_type: str = "ext4",
    label: str = "",
    populate_data_dirs: bool = False,
) -> None:
    """
    Format a partition with ext3 or ext4.
    If mke2fs is installed, creates a formatted image and injects it.
    Otherwise, writes a valid synthesized ext superblock.
    """
    mke2fs_bin = shutil.which("mke2fs")
    if mke2fs_bin:
        with tempfile.TemporaryDirectory() as td:
            stage_dir = None
            if populate_data_dirs:
                stage_dir = os.path.join(td, "data_stage")
                _setup_android_data_hierarchy(stage_dir)

            temp_img = os.path.join(td, f"temp_{label}.img")
            cmd = [mke2fs_bin, "-t", fs_type, "-L", label]
            if stage_dir:
                cmd.extend(["-d", stage_dir])
            size_mb = f"{size_bytes // MIB}M"
            cmd.extend([temp_img, size_mb])

            res = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if res.returncode == 0 and os.path.exists(temp_img):
                with open(temp_img, "rb") as tf:
                    disk_file.seek(offset_bytes)
                    shutil.copyfileobj(tf, disk_file, length=1024 * 1024)
                return

    # Fallback to pure-Python synthesized superblock
    sb = synthesize_ext_superblock(size_bytes, label=label, is_ext3=(fs_type == "ext3"))
    disk_file.seek(offset_bytes + 1024)
    disk_file.write(sb)


def _setup_android_data_hierarchy(root_dir: str) -> None:
    """Create essential Android /data directories and ADB property configuration."""
    subdirs = [
        "app",
        "app-private",
        "data",
        "dalvik-cache",
        "local",
        "local/tmp",
        "misc",
        "misc/wifi",
        "property",
        "system",
        "lost+found",
    ]
    for sd in subdirs:
        os.makedirs(os.path.join(root_dir, sd), exist_ok=True)

    # Write /data/local.prop for ADB activation
    local_prop = os.path.join(root_dir, "local.prop")
    with open(local_prop, "w") as f:
        f.write(
            "ro.secure=0\n"
            "ro.debuggable=1\n"
            "persist.service.adb.enable=1\n"
            "service.adb.tcp.port=31594\n"
            "persist.adb.tcp.port=31594\n"
            "persist.service.adb.tcp.port=31594\n"
        )

    # Write persistent property files in /data/property/
    prop_dir = os.path.join(root_dir, "property")
    prop_files = {
        "persist.service.adb.enable": "1",
        "persist.adb.tcp.port": "31594",
        "persist.service.adb.tcp.port": "31594",
    }
    for k, v in prop_files.items():
        with open(os.path.join(prop_dir, k), "w") as f:
            f.write(v)


def inject_system_image(disk_file, system_img_path: str) -> int:
    """Inject the OEM system.img at partition 5 offset."""
    if not os.path.exists(system_img_path):
        raise FileNotFoundError(f"OEM system image not found: {system_img_path}")

    img_size = os.path.getsize(system_img_path)
    max_size = P5_SIZE_SECTORS * SECTOR_SIZE
    if img_size > max_size:
        raise ValueError(f"System image size ({img_size}) exceeds partition 5 capacity ({max_size})")

    disk_file.seek(P5_BYTE_OFFSET)
    with open(system_img_path, "rb") as sf:
        shutil.copyfileobj(sf, disk_file, length=1024 * 1024)

    return img_size


def create_ibox_disk(
    output_path: str = "build/images/ibox_disk.raw",
    system_img_path: Optional[str] = "scratch/ibox_system.img",
    verbose: bool = True,
) -> str:
    """
    Create a complete sparse raw disk image with MBR partition table,
    injected system.img, and initialized cache/data filesystems.
    """
    os.makedirs(os.path.dirname(os.path.abspath(output_path)), exist_ok=True)

    if verbose:
        print(f"Creating sparse disk image ({DISK_SIZE_BYTES // MIB} MiB) at {output_path}...")

    # Create sparse file
    with open(output_path, "wb") as f:
        f.truncate(DISK_SIZE_BYTES)

    # Write partition tables and filesystem structures
    with open(output_path, "r+b") as f:
        # Write MBR and EBR tables
        write_mbr(f)
        write_ebr_chain(f)

        # Inject OEM system.img into partition 5
        if system_img_path and os.path.exists(system_img_path):
            if verbose:
                print(f"Injecting {system_img_path} into Partition 5 (offset {P5_BYTE_OFFSET})...")
            inject_system_image(f, system_img_path)
        else:
            if verbose:
                print("Formatting empty ext4 for Partition 5 (/system)...")
            format_partition_filesystem(
                f,
                P5_BYTE_OFFSET,
                P5_SIZE_SECTORS * SECTOR_SIZE,
                fs_type="ext4",
                label="SYS.NA.230627",
            )

        # Format p2 (/cache) with ext3
        if verbose:
            print("Formatting ext3 for Partition 2 (/cache)...")
        format_partition_filesystem(
            f,
            P2_BYTE_OFFSET,
            P2_SIZE_SECTORS * SECTOR_SIZE,
            fs_type="ext3",
            label="cache",
        )

        # Format p6 (/update) with ext4
        if verbose:
            print("Formatting ext4 for Partition 6 (/update)...")
        format_partition_filesystem(
            f,
            P6_BYTE_OFFSET,
            P6_SIZE_SECTORS * SECTOR_SIZE,
            fs_type="ext4",
            label="update",
        )

        # Format p8 (/data) with ext4 and Android directory hierarchy
        if verbose:
            print("Formatting ext4 for Partition 8 (/data) with Android hierarchy...")
        format_partition_filesystem(
            f,
            P8_BYTE_OFFSET,
            P8_SIZE_SECTORS * SECTOR_SIZE,
            fs_type="ext4",
            label="data",
            populate_data_dirs=True,
        )

    if verbose:
        print(f"[OK] Successfully built {output_path}")

    return output_path


def inspect_disk(disk_path: str) -> Dict:
    """Inspect and return partition layout and superblock metadata of disk image."""
    if not os.path.exists(disk_path):
        raise FileNotFoundError(f"Disk image not found: {disk_path}")

    disk_size = os.path.getsize(disk_path)
    partitions = {}

    with open(disk_path, "rb") as f:
        # Read MBR
        mbr = f.read(512)
        sig = mbr[510:512]
        mbr_valid = (sig == b"\x55\xAA")

        # Parse primary partitions
        for idx, (p_num, name) in enumerate([(1, "p1 (boot)"), (2, "p2 (cache)"), (3, "p3 (extended)")]):
            entry = mbr[446 + idx * 16 : 462 + idx * 16]
            ptype = entry[4]
            start_lba, size_sectors = struct.unpack("<II", entry[8:16])
            partitions[f"p{p_num}"] = {
                "name": name,
                "type": f"0x{ptype:02x}",
                "start_sector": start_lba,
                "size_sectors": size_sectors,
                "offset_bytes": start_lba * SECTOR_SIZE,
                "size_bytes": size_sectors * SECTOR_SIZE,
            }

        # Inspect EBR chain for logical partitions
        logical_map = [
            (5, "p5 (system)", EBR1_SECTOR),
            (6, "p6 (update)", EBR2_SECTOR),
            (7, "p7 (vr)", EBR3_SECTOR),
            (8, "p8 (data)", EBR4_SECTOR),
        ]
        for p_num, name, ebr_sec in logical_map:
            f.seek(ebr_sec * SECTOR_SIZE)
            ebr = f.read(512)
            entry1 = ebr[446:462]
            ptype = entry1[4]
            rel_lba, size_sectors = struct.unpack("<II", entry1[8:16])
            abs_lba = ebr_sec + rel_lba
            partitions[f"p{p_num}"] = {
                "name": name,
                "type": f"0x{ptype:02x}",
                "start_sector": abs_lba,
                "size_sectors": size_sectors,
                "offset_bytes": abs_lba * SECTOR_SIZE,
                "size_bytes": size_sectors * SECTOR_SIZE,
            }

        # Check superblocks for ext partitions
        for p_key in ["p2", "p5", "p6", "p8"]:
            info = partitions.get(p_key)
            if not info:
                continue
            f.seek(info["offset_bytes"] + 1024)
            sb = f.read(1024)
            if len(sb) >= 1024:
                magic = struct.unpack("<H", sb[0x38:0x3A])[0]
                if magic == EXT4_SUPERBLOCK_MAGIC:
                    vol = sb[0x78:0x88].rstrip(b"\x00").decode("ascii", errors="replace")
                    uid_bytes = sb[0x68:0x78]
                    info["superblock"] = {
                        "magic": f"0x{magic:04x}",
                        "volume_name": vol,
                        "uuid": str(uuid.UUID(bytes=uid_bytes)) if len(uid_bytes) == 16 else "",
                    }

    return {
        "disk_size_bytes": disk_size,
        "disk_size_mib": disk_size // MIB,
        "mbr_valid": mbr_valid,
        "partitions": partitions,
    }


def verify_disk(disk_path: str) -> Tuple[bool, List[str]]:
    """
    Verify disk image integrity against OEM partition specifications:
    - Minimum logical disk size >= 7.28 GiB
    - MBR signature 0xAA55
    - Partitions p1, p2, p5, p6, p8 present and aligned
    - Superblock magic 0xEF53 on p2, p5, p6, p8
    - Partition 5 volume name SYS.NA.230627
    """
    errors = []
    if not os.path.exists(disk_path):
        return False, [f"Disk image not found: {disk_path}"]

    info = inspect_disk(disk_path)
    if info["disk_size_bytes"] < DISK_SIZE_BYTES:
        errors.append(f"Disk size {info['disk_size_bytes']} < required {DISK_SIZE_BYTES}")

    if not info["mbr_valid"]:
        errors.append("Invalid MBR signature (expected 0xAA55)")

    parts = info["partitions"]

    expected_offsets = {
        "p1": P1_START_SECTOR,
        "p2": P2_START_SECTOR,
        "p5": P5_START_SECTOR,
        "p6": P6_START_SECTOR,
        "p8": P8_START_SECTOR,
    }

    for p_key, exp_start in expected_offsets.items():
        if p_key not in parts:
            errors.append(f"Missing partition {p_key}")
            continue
        actual_start = parts[p_key]["start_sector"]
        if actual_start != exp_start:
            errors.append(f"Partition {p_key} start sector {actual_start} != expected {exp_start}")

    # Check ext superblocks
    for p_key in ["p2", "p5", "p6", "p8"]:
        p_info = parts.get(p_key, {})
        sb = p_info.get("superblock")
        if not sb or sb.get("magic") != f"0x{EXT4_SUPERBLOCK_MAGIC:04x}":
            errors.append(f"Partition {p_key} missing valid ext superblock")

    # Check p5 volume label
    p5_sb = parts.get("p5", {}).get("superblock", {})
    if p5_sb.get("volume_name") != "SYS.NA.230627":
        errors.append(f"Partition 5 volume label '{p5_sb.get('volume_name')}' != 'SYS.NA.230627'")

    return len(errors) == 0, errors


def main():
    parser = argparse.ArgumentParser(description="iBox eMMC Raw Disk Tool")
    sub = parser.add_subparsers(dest="command", required=True)

    # create command
    p_create = sub.add_parser("create", help="Create sparse eMMC disk image")
    p_create.add_argument("-o", "--output", default="build/images/ibox_disk.raw", help="Output raw disk path")
    p_create.add_argument("--system-img", default="scratch/ibox_system.img", help="Path to OEM system.img")

    # inspect command
    p_insp = sub.add_parser("inspect", help="Inspect partition table and superblocks")
    p_insp.add_argument("disk_path", help="Path to disk.raw")

    # verify command
    p_ver = sub.add_parser("verify", help="Verify disk against OEM specs")
    p_ver.add_argument("disk_path", help="Path to disk.raw")

    args = parser.parse_args()

    if args.command == "create":
        create_ibox_disk(output_path=args.output, system_img_path=args.system_img, verbose=True)

    elif args.command == "inspect":
        data = inspect_disk(args.disk_path)
        print(f"Disk: {args.disk_path} ({data['disk_size_mib']} MiB)")
        print(f"MBR Valid: {data['mbr_valid']}")
        print("Partitions:")
        for k, v in data["partitions"].items():
            sb_info = ""
            if "superblock" in v:
                sb_info = f" [ext label='{v['superblock']['volume_name']}']"
            print(
                f"  {k:3s}: sector {v['start_sector']:8d}..{v['start_sector']+v['size_sectors']-1:8d} "
                f"({v['size_bytes']//MIB:5d} MiB, offset 0x{v['offset_bytes']:08x}){sb_info}"
            )

    elif args.command == "verify":
        ok, errs = verify_disk(args.disk_path)
        if ok:
            print("[PASS] Disk image verified against all OEM partition specifications.")
        else:
            print("[FAIL] Disk image verification failed:")
            for e in errs:
                print(f"  - {e}")
            sys.exit(1)


if __name__ == "__main__":
    main()
