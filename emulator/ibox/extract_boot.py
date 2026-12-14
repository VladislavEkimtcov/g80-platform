#!/usr/bin/env python3
"""
emulator/ibox/extract_boot.py - Android Boot Image Extractor & Repacker for iBox TCU

Handles:
- Android boot image header parsing (magic 'ANDROID!', page_size 2048).
- Extraction of kernel zImage (legacy uImage at page 1, load addr 0x70008000).
- Extraction of ramdisk.cpio.gz (at page 1508).
- Ramdisk unpack / repack (cpio newc format) with file permissions & symlinks.
- Patching default.prop with root ADB & tcp port configuration.
- Repacking of ramdisk and Android boot image.
"""

import argparse
import gzip
import hashlib
import io
import json
import os
import stat
import struct
import sys
import time
import zlib
from typing import Dict, List, Optional, Tuple

# Android boot image constants
BOOT_MAGIC = b"ANDROID!"
BOOT_MAGIC_SIZE = 8
BOOT_NAME_SIZE = 16
BOOT_ARGS_SIZE = 512
BOOT_EXTRA_ARGS_SIZE = 1024

# U-Boot uImage constants
UIMAGE_MAGIC = 0x27051956
IH_OS_LINUX = 5
IH_ARCH_ARM = 2
IH_TYPE_KERNEL = 2
IH_TYPE_RAMDISK = 3
IH_COMP_NONE = 0
IH_COMP_GZIP = 1

# CPIO newc constants
CPIO_MAGIC = b"070701"
CPIO_TRAILER = b"TRAILER!!!\x00"

# Target ADB properties
REQUIRED_PROPS = {
    "ro.secure": "0",
    "ro.debuggable": "1",
    "persist.service.adb.enable": "1",
    "service.adb.tcp.port": "31594",
    "persist.adb.tcp.port": "31594",
}


class BootImageHeader:
    """Represents an Android boot image v0 header."""

    def __init__(
        self,
        kernel_size: int = 0,
        kernel_addr: int = 0x10008000,
        ramdisk_size: int = 0,
        ramdisk_addr: int = 0x11000000,
        second_size: int = 0,
        second_addr: int = 0x10F00000,
        tags_addr: int = 0x10000100,
        page_size: int = 2048,
        unused0: int = 0,
        unused1: int = 0,
        name: bytes = b"",
        cmdline: bytes = b"",
        image_id: bytes = b"",
    ):
        self.magic = BOOT_MAGIC
        self.kernel_size = kernel_size
        self.kernel_addr = kernel_addr
        self.ramdisk_size = ramdisk_size
        self.ramdisk_addr = ramdisk_addr
        self.second_size = second_size
        self.second_addr = second_addr
        self.tags_addr = tags_addr
        self.page_size = page_size
        self.unused0 = unused0
        self.unused1 = unused1
        self.name = name[:BOOT_NAME_SIZE]
        self.cmdline = cmdline[:BOOT_ARGS_SIZE]
        self.image_id = image_id[:32].ljust(32, b"\x00")

    @classmethod
    def from_bytes(cls, data: bytes) -> "BootImageHeader":
        if len(data) < 608:
            raise ValueError(f"Header data too short ({len(data)} bytes, need >= 608)")
        magic = data[:BOOT_MAGIC_SIZE]
        if magic != BOOT_MAGIC:
            raise ValueError(f"Invalid boot image magic: {magic!r}, expected {BOOT_MAGIC!r}")

        fields = struct.unpack("<8s10I16s512s32s", data[:608])
        return cls(
            kernel_size=fields[1],
            kernel_addr=fields[2],
            ramdisk_size=fields[3],
            ramdisk_addr=fields[4],
            second_size=fields[5],
            second_addr=fields[6],
            tags_addr=fields[7],
            page_size=fields[8],
            unused0=fields[9],
            unused1=fields[10],
            name=fields[11].rstrip(b"\x00"),
            cmdline=fields[12].rstrip(b"\x00"),
            image_id=fields[13],
        )

    def to_bytes(self) -> bytes:
        raw_name = self.name.ljust(BOOT_NAME_SIZE, b"\x00")
        raw_cmdline = self.cmdline.ljust(BOOT_ARGS_SIZE, b"\x00")
        raw_id = self.image_id.ljust(32, b"\x00")

        header_bytes = struct.pack(
            "<8s10I16s512s32s",
            self.magic,
            self.kernel_size,
            self.kernel_addr,
            self.ramdisk_size,
            self.ramdisk_addr,
            self.second_size,
            self.second_addr,
            self.tags_addr,
            self.page_size,
            self.unused0,
            self.unused1,
            raw_name,
            raw_cmdline,
            raw_id,
        )
        # Pad to page_size
        pad_len = self.page_size - len(header_bytes)
        if pad_len > 0:
            header_bytes += b"\x00" * pad_len
        return header_bytes

    def page_count(self, size: int) -> int:
        return (size + self.page_size - 1) // self.page_size

    @property
    def kernel_page(self) -> int:
        return 1

    @property
    def kernel_offset(self) -> int:
        return self.kernel_page * self.page_size

    @property
    def ramdisk_page(self) -> int:
        return 1 + self.page_count(self.kernel_size)

    @property
    def ramdisk_offset(self) -> int:
        return self.ramdisk_page * self.page_size

    @property
    def second_page(self) -> int:
        return self.ramdisk_page + self.page_count(self.ramdisk_size)

    @property
    def second_offset(self) -> int:
        return self.second_page * self.page_size

    def to_dict(self) -> dict:
        return {
            "kernel_size": self.kernel_size,
            "kernel_addr": f"0x{self.kernel_addr:08x}",
            "kernel_offset": self.kernel_offset,
            "kernel_page": self.kernel_page,
            "ramdisk_size": self.ramdisk_size,
            "ramdisk_addr": f"0x{self.ramdisk_addr:08x}",
            "ramdisk_offset": self.ramdisk_offset,
            "ramdisk_page": self.ramdisk_page,
            "second_size": self.second_size,
            "second_addr": f"0x{self.second_addr:08x}",
            "tags_addr": f"0x{self.tags_addr:08x}",
            "page_size": self.page_size,
            "name": self.name.rstrip(b"\x00").decode("ascii", errors="replace"),
            "cmdline": self.cmdline.rstrip(b"\x00").decode("ascii", errors="replace"),
            "id": self.image_id.hex(),
        }


class UImageHeader:
    """Represents a U-Boot uImage 64-byte header."""

    def __init__(
        self,
        size: int,
        load_addr: int = 0x70008000,
        ep: int = 0x70008000,
        image_type: int = IH_TYPE_KERNEL,
        name: str = "Linux Kernel",
        os_type: int = IH_OS_LINUX,
        arch_type: int = IH_ARCH_ARM,
        comp: int = IH_COMP_NONE,
        time_stamp: Optional[int] = None,
        dcrc: int = 0,
        hcrc: int = 0,
    ):
        self.magic = UIMAGE_MAGIC
        self.hcrc = hcrc
        self.time = time_stamp or int(time.time())
        self.size = size
        self.load_addr = load_addr
        self.ep = ep
        self.dcrc = dcrc
        self.os = os_type
        self.arch = arch_type
        self.type = image_type
        self.comp = comp
        self.name = name

    @classmethod
    def from_bytes(cls, data: bytes) -> "UImageHeader":
        if len(data) < 64:
            raise ValueError(f"UImage header too short: {len(data)} bytes, need 64")
        fields = struct.unpack(">7I4B32s", data[:64])
        magic = fields[0]
        if magic != UIMAGE_MAGIC:
            raise ValueError(f"Invalid uImage magic: {hex(magic)}, expected {hex(UIMAGE_MAGIC)}")
        name = fields[11].rstrip(b"\x00").decode("ascii", errors="replace")
        return cls(
            size=fields[3],
            load_addr=fields[4],
            ep=fields[5],
            image_type=fields[9],
            name=name,
            os_type=fields[7],
            arch_type=fields[8],
            comp=fields[10],
            time_stamp=fields[2],
            dcrc=fields[6],
            hcrc=fields[1],
        )

    @classmethod
    def create(
        cls,
        payload: bytes,
        load_addr: int = 0x70008000,
        ep: int = 0x70008000,
        image_type: int = IH_TYPE_KERNEL,
        name: str = "Linux Kernel",
        os_type: int = IH_OS_LINUX,
        arch_type: int = IH_ARCH_ARM,
        comp: int = IH_COMP_NONE,
    ) -> bytes:
        size = len(payload)
        dcrc = zlib.crc32(payload) & 0xFFFFFFFF
        ts = int(time.time())
        raw_name = name.encode("ascii")[:32].ljust(32, b"\x00")

        # First pass with hcrc = 0
        hdr = struct.pack(
            ">7I4B32s",
            UIMAGE_MAGIC,
            0,
            ts,
            size,
            load_addr,
            ep,
            dcrc,
            os_type,
            arch_type,
            image_type,
            comp,
            raw_name,
        )
        hcrc = zlib.crc32(hdr) & 0xFFFFFFFF

        # Second pass with calculated hcrc
        hdr = struct.pack(
            ">7I4B32s",
            UIMAGE_MAGIC,
            hcrc,
            ts,
            size,
            load_addr,
            ep,
            dcrc,
            os_type,
            arch_type,
            image_type,
            comp,
            raw_name,
        )
        return hdr + payload

    def to_dict(self) -> dict:
        return {
            "magic": f"0x{self.magic:08x}",
            "hcrc": f"0x{self.hcrc:08x}",
            "time": self.time,
            "size": self.size,
            "load_addr": f"0x{self.load_addr:08x}",
            "ep": f"0x{self.ep:08x}",
            "dcrc": f"0x{self.dcrc:08x}",
            "os": self.os,
            "arch": self.arch,
            "type": self.type,
            "comp": self.comp,
            "name": self.name,
        }


def parse_cpio(data: bytes) -> List[Dict]:
    """Parse a newc format CPIO archive into records."""
    pos = 0
    records = []
    while pos + 110 <= len(data):
        magic = data[pos : pos + 6]
        if magic != CPIO_MAGIC:
            break
        hdr = data[pos : pos + 110]
        ino = int(hdr[6:14], 16)
        mode = int(hdr[14:22], 16)
        uid = int(hdr[22:30], 16)
        gid = int(hdr[30:38], 16)
        nlink = int(hdr[38:46], 16)
        mtime = int(hdr[46:54], 16)
        filesize = int(hdr[54:62], 16)
        maj = int(hdr[62:70], 16)
        minor = int(hdr[70:78], 16)
        rmaj = int(hdr[78:86], 16)
        rmin = int(hdr[86:94], 16)
        namesize = int(hdr[94:102], 16)

        name_bytes = data[pos + 110 : pos + 110 + namesize - 1]
        name = name_bytes.decode("utf-8", errors="replace")

        pad_name = (4 - ((110 + namesize) % 4)) % 4
        file_start = pos + 110 + namesize + pad_name
        file_data = data[file_start : file_start + filesize]
        pad_data = (4 - (filesize % 4)) % 4
        pos = file_start + filesize + pad_data

        if name == "TRAILER!!!":
            break
        records.append(
            {
                "name": name,
                "ino": ino,
                "mode": mode,
                "uid": uid,
                "gid": gid,
                "nlink": nlink,
                "mtime": mtime,
                "filesize": filesize,
                "maj": maj,
                "min": minor,
                "rmaj": rmaj,
                "rmin": rmin,
                "data": file_data,
            }
        )
    return records


def build_cpio(records: List[Dict]) -> bytes:
    """Pack records into a newc CPIO archive padded to 512 bytes."""
    out = bytearray()
    for i, r in enumerate(records, 1):
        name_bytes = r["name"].encode("utf-8") + b"\x00"
        namesize = len(name_bytes)
        filesize = len(r["data"])
        ino = r.get("ino", i)
        mode = r.get("mode", 0o100644)
        uid = r.get("uid", 0)
        gid = r.get("gid", 0)
        nlink = r.get("nlink", 1)
        mtime = r.get("mtime", int(time.time()))
        maj = r.get("maj", 0)
        minor = r.get("min", 0)
        rmaj = r.get("rmaj", 0)
        rmin = r.get("rmin", 0)

        hdr_str = (
            f"070701{ino:08X}{mode:08X}{uid:08X}{gid:08X}"
            f"{nlink:08X}{mtime:08X}{filesize:08X}{maj:08X}{minor:08X}"
            f"{rmaj:08X}{rmin:08X}{namesize:08X}00000000"
        )
        out.extend(hdr_str.encode("ascii"))
        out.extend(name_bytes)
        pad_name = (4 - ((110 + namesize) % 4)) % 4
        out.extend(b"\x00" * pad_name)
        out.extend(r["data"])
        pad_data = (4 - (filesize % 4)) % 4
        out.extend(b"\x00" * pad_data)

    # Append TRAILER!!!
    trailer_bytes = b"TRAILER!!!\x00"
    namesize = len(trailer_bytes)
    hdr_str = (
        f"070701{0:08X}{0:08X}{0:08X}{0:08X}"
        f"{1:08X}{0:08X}{0:08X}{0:08X}{0:08X}"
        f"{0:08X}{0:08X}{namesize:08X}00000000"
    )
    out.extend(hdr_str.encode("ascii"))
    out.extend(trailer_bytes)
    pad_name = (4 - ((110 + namesize) % 4)) % 4
    out.extend(b"\x00" * pad_name)

    # Pad whole archive to 512 bytes
    if len(out) % 512 != 0:
        out.extend(b"\x00" * (512 - (len(out) % 512)))
    return bytes(out)


def unpack_ramdisk(cpio_bytes: bytes, target_dir: str) -> None:
    """Unpack CPIO bytes into target directory with file permissions and symlinks."""
    os.makedirs(target_dir, exist_ok=True)
    records = parse_cpio(cpio_bytes)
    meta = {}

    for r in records:
        name = r["name"]
        rel_path = os.path.normpath(name)
        full_path = os.path.join(target_dir, rel_path)
        mode = r["mode"]
        meta[name] = {
            "mode": oct(mode),
            "uid": r["uid"],
            "gid": r["gid"],
            "mtime": r["mtime"],
            "ino": r["ino"],
        }

        if stat.S_ISDIR(mode):
            os.makedirs(full_path, exist_ok=True)
        elif stat.S_ISLNK(mode):
            os.makedirs(os.path.dirname(full_path), exist_ok=True)
            if os.path.lexists(full_path):
                os.remove(full_path)
            link_target = r["data"].decode("utf-8", errors="replace")
            os.symlink(link_target, full_path)
        elif stat.S_ISREG(mode):
            os.makedirs(os.path.dirname(full_path), exist_ok=True)
            with open(full_path, "wb") as f:
                f.write(r["data"])
            try:
                os.chmod(full_path, mode & 0o7777)
            except OSError:
                pass

    # Save metadata manifest for deterministic repacking
    with open(os.path.join(target_dir, ".cpio_meta.json"), "w") as f:
        json.dump(meta, f, indent=2)


def pack_ramdisk(source_dir: str) -> bytes:
    """Pack directory into CPIO archive using metadata manifest if available."""
    meta_path = os.path.join(source_dir, ".cpio_meta.json")
    meta = {}
    if os.path.exists(meta_path):
        with open(meta_path, "r") as f:
            meta = json.load(f)

    # Walk directory collecting all items
    entries = []
    for root, dirs, files in os.walk(source_dir):
        # Sort for deterministic packing
        dirs.sort()
        files.sort()
        for d in dirs:
            full = os.path.join(root, d)
            rel = os.path.relpath(full, source_dir).replace("\\", "/")
            entries.append((rel, "dir", full))
        for fn in files:
            if fn == ".cpio_meta.json" or fn == ".DS_Store":
                continue
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, source_dir).replace("\\", "/")
            entries.append((rel, "file", full))

    # Sort entries by name
    entries.sort(key=lambda x: x[0])

    records = []
    for i, (name, kind, full) in enumerate(entries, 1):
        m = meta.get(name, {})
        m_mode = int(m["mode"], 8) if "mode" in m else None
        uid = m.get("uid", 0)
        gid = m.get("gid", 0)
        mtime = m.get("mtime", int(time.time()))
        ino = m.get("ino", i)

        if os.path.islink(full):
            target = os.readlink(full).encode("utf-8")
            mode = m_mode or (stat.S_IFLNK | 0o750)
            records.append({
                "name": name,
                "ino": ino,
                "mode": mode,
                "uid": uid,
                "gid": gid,
                "nlink": 1,
                "mtime": mtime,
                "filesize": len(target),
                "maj": 0, "min": 0, "rmaj": 0, "rmin": 0,
                "data": target,
            })
        elif os.path.isdir(full):
            mode = m_mode or (stat.S_IFDIR | 0o755)
            records.append({
                "name": name,
                "ino": ino,
                "mode": mode,
                "uid": uid,
                "gid": gid,
                "nlink": 2,
                "mtime": mtime,
                "filesize": 0,
                "maj": 0, "min": 0, "rmaj": 0, "rmin": 0,
                "data": b"",
            })
        else:
            with open(full, "rb") as f:
                content = f.read()
            # Default permissions: 0750 if in sbin or executable, else 0644
            def_perm = 0o750 if ("sbin" in name or name == "init") else 0o644
            mode = m_mode or (stat.S_IFREG | def_perm)
            records.append({
                "name": name,
                "ino": ino,
                "mode": mode,
                "uid": uid,
                "gid": gid,
                "nlink": 1,
                "mtime": mtime,
                "filesize": len(content),
                "maj": 0, "min": 0, "rmaj": 0, "rmin": 0,
                "data": content,
            })

    return build_cpio(records)


def patch_default_prop(prop_content: str, props: Optional[Dict[str, str]] = None) -> str:
    """
    Patch properties into default.prop text.
    If property key exists, updates its value; otherwise appends it.
    """
    targets = dict(props or REQUIRED_PROPS)
    lines = prop_content.splitlines()
    seen = set()
    new_lines = []

    for line in lines:
        stripped = line.strip()
        if stripped.startswith("#") or not stripped or "=" not in stripped:
            new_lines.append(line)
            continue
        key, _ = stripped.split("=", 1)
        key = key.strip()
        if key in targets:
            new_lines.append(f"{key}={targets[key]}")
            seen.add(key)
        else:
            new_lines.append(line)

    # Append remaining keys
    remaining = [k for k in targets if k not in seen]
    if remaining:
        new_lines.append("\n# ADB and Debug Configuration (Injected)")
        for k in remaining:
            new_lines.append(f"{k}={targets[k]}")

    return "\n".join(new_lines) + "\n"


def compute_boot_id(kernel: bytes, ramdisk: bytes, second: bytes = b"") -> bytes:
    """Calculate the 20-byte SHA-1 hash for the Android boot header."""
    ctx = hashlib.sha1()
    ctx.update(kernel)
    ctx.update(struct.pack("<I", len(kernel)))
    ctx.update(ramdisk)
    ctx.update(struct.pack("<I", len(ramdisk)))
    ctx.update(second)
    ctx.update(struct.pack("<I", len(second)))
    return ctx.digest()


def extract_boot_image(
    boot_img_path: str,
    output_dir: str,
    patch_prop: bool = True,
) -> Tuple[BootImageHeader, Optional[UImageHeader]]:
    """
    Extract Android boot image into output directory.
    Extracts zImage (legacy uImage at page 1), ramdisk.cpio.gz (at page 1508),
    and unpacks ramdisk with default.prop patched.
    """
    os.makedirs(output_dir, exist_ok=True)

    with open(boot_img_path, "rb") as f:
        img_data = f.read()

    header = BootImageHeader.from_bytes(img_data)

    # Extract kernel section
    k_start = header.kernel_offset
    k_end = k_start + header.kernel_size
    kernel_blob = img_data[k_start:k_end]

    uimage_hdr = None
    zimage_data = kernel_blob
    if kernel_blob[:4] == struct.pack(">I", UIMAGE_MAGIC):
        uimage_hdr = UImageHeader.from_bytes(kernel_blob)
        # zImage is the payload following the 64-byte uImage header
        zimage_data = kernel_blob[64 : 64 + uimage_hdr.size]

    # Save kernel files
    with open(os.path.join(output_dir, "uImage"), "wb") as f:
        f.write(kernel_blob)
    with open(os.path.join(output_dir, "zImage"), "wb") as f:
        f.write(zimage_data)

    # Extract ramdisk section
    rd_start = header.ramdisk_offset
    rd_end = rd_start + header.ramdisk_size
    ramdisk_blob = img_data[rd_start:rd_end]

    # Check if ramdisk is wrapped in uImage
    ramdisk_gz = ramdisk_blob
    if ramdisk_blob[:4] == struct.pack(">I", UIMAGE_MAGIC):
        rd_uimg = UImageHeader.from_bytes(ramdisk_blob)
        with open(os.path.join(output_dir, "ramdisk.uimage"), "wb") as f:
            f.write(ramdisk_blob)
        ramdisk_gz = ramdisk_blob[64 : 64 + rd_uimg.size]

    with open(os.path.join(output_dir, "ramdisk.cpio.gz"), "wb") as f:
        f.write(ramdisk_gz)

    # Decompress ramdisk
    ramdisk_cpio = gzip.decompress(ramdisk_gz)
    with open(os.path.join(output_dir, "ramdisk.cpio"), "wb") as f:
        f.write(ramdisk_cpio)

    # Unpack ramdisk
    rd_dir = os.path.join(output_dir, "ramdisk")
    unpack_ramdisk(ramdisk_cpio, rd_dir)

    # Patch default.prop if requested
    if patch_prop:
        prop_file = os.path.join(rd_dir, "default.prop")
        if os.path.exists(prop_file):
            with open(prop_file, "r") as pf:
                cur_text = pf.read()
            patched = patch_default_prop(cur_text)
            with open(prop_file, "w") as pf:
                pf.write(patched)

    # Save metadata summary
    summary = {
        "boot_header": header.to_dict(),
        "uimage_header": uimage_hdr.to_dict() if uimage_hdr else None,
    }
    with open(os.path.join(output_dir, "boot_info.json"), "w") as sf:
        json.dump(summary, sf, indent=2)

    return header, uimage_hdr


def repack_boot_image(
    kernel_path: str,
    ramdisk_path: str,
    output_path: str,
    cmdline: str = "",
    name: str = "KRNL.E400.230627",
    kernel_addr: int = 0x10008000,
    ramdisk_addr: int = 0x11000000,
    tags_addr: int = 0x10000100,
    page_size: int = 2048,
) -> int:
    """Repack kernel and ramdisk into an Android boot image."""
    with open(kernel_path, "rb") as f:
        kernel_data = f.read()

    with open(ramdisk_path, "rb") as f:
        ramdisk_data = f.read()

    # Calculate SHA1 id
    img_id = compute_boot_id(kernel_data, ramdisk_data)

    header = BootImageHeader(
        kernel_size=len(kernel_data),
        kernel_addr=kernel_addr,
        ramdisk_size=len(ramdisk_data),
        ramdisk_addr=ramdisk_addr,
        second_size=0,
        second_addr=0x10F00000,
        tags_addr=tags_addr,
        page_size=page_size,
        name=name.encode("ascii")[:16],
        cmdline=cmdline.encode("ascii")[:512],
        image_id=img_id,
    )

    hdr_bytes = header.to_bytes()

    # Align sections to page_size
    def pad(b: bytes) -> bytes:
        r = len(b) % page_size
        return b if r == 0 else b + (b"\x00" * (page_size - r))

    with open(output_path, "wb") as f:
        f.write(hdr_bytes)
        f.write(pad(kernel_data))
        f.write(pad(ramdisk_data))

    return os.path.getsize(output_path)


def main():
    parser = argparse.ArgumentParser(description="iBox Android Boot Image Tool")
    sub = parser.add_subparsers(dest="command", required=True)

    # unpack command
    p_unpack = sub.add_parser("unpack", help="Unpack Android boot image")
    p_unpack.add_argument("boot_img", help="Path to boot.img / uboot.img")
    p_unpack.add_argument("-o", "--output", default="build/boot_extracted", help="Output directory")
    p_unpack.add_argument("--no-patch", action="store_true", help="Do not patch default.prop with ADB properties")

    # repack-ramdisk command
    p_rd = sub.add_parser("repack-ramdisk", help="Pack directory into ramdisk.cpio.gz")
    p_rd.add_argument("source_dir", help="Unpacked ramdisk directory")
    p_rd.add_argument("-o", "--output", default="build/images/ramdisk.cpio.gz", help="Output ramdisk path")
    p_rd.add_argument("--uimage", action="store_true", help="Wrap ramdisk in U-Boot uImage header")

    # repack-boot command
    p_repack = sub.add_parser("repack-boot", help="Repack kernel and ramdisk into boot.img")
    p_repack.add_argument("--kernel", required=True, help="Path to kernel (zImage or uImage)")
    p_repack.add_argument("--ramdisk", required=True, help="Path to ramdisk (cpio.gz or uImage)")
    p_repack.add_argument("-o", "--output", default="build/images/boot.img", help="Output boot.img path")
    p_repack.add_argument("--cmdline", default="", help="Kernel command line")
    p_repack.add_argument("--name", default="KRNL.E400.230627", help="Board/Image name")

    # patch-prop command
    p_prop = sub.add_parser("patch-prop", help="Patch default.prop file directly")
    p_prop.add_argument("prop_file", help="Path to default.prop or ramdisk directory")

    args = parser.parse_args()

    if args.command == "unpack":
        hdr, uhdr = extract_boot_image(args.boot_img, args.output, patch_prop=not args.no_patch)
        print(f"[OK] Boot image unpacked successfully to {args.output}")
        print(f"  Kernel: size={hdr.kernel_size} load={hex(hdr.kernel_addr)} page={hdr.kernel_page}")
        print(f"  Ramdisk: size={hdr.ramdisk_size} load={hex(hdr.ramdisk_addr)} page={hdr.ramdisk_page}")
        if uhdr:
            print(f"  uImage: name='{uhdr.name}' load={hex(uhdr.load_addr)} ep={hex(uhdr.ep)}")

    elif args.command == "repack-ramdisk":
        cpio_data = pack_ramdisk(args.source_dir)
        gz_data = gzip.compress(cpio_data, compresslevel=9)
        payload = gz_data
        if args.uimage:
            payload = UImageHeader.create(
                gz_data,
                load_addr=0,
                ep=0,
                image_type=IH_TYPE_RAMDISK,
                name="Android Root Filesystem",
            )
        os.makedirs(os.path.dirname(os.path.abspath(args.output)), exist_ok=True)
        with open(args.output, "wb") as f:
            f.write(payload)
        print(f"[OK] Packed ramdisk to {args.output} ({len(payload)} bytes)")

    elif args.command == "repack-boot":
        sz = repack_boot_image(
            kernel_path=args.kernel,
            ramdisk_path=args.ramdisk,
            output_path=args.output,
            cmdline=args.cmdline,
            name=args.name,
        )
        print(f"[OK] Repacked boot image to {args.output} ({sz} bytes)")

    elif args.command == "patch-prop":
        target = args.prop_file
        if os.path.isdir(target):
            target = os.path.join(target, "default.prop")
        with open(target, "r") as f:
            content = f.read()
        patched = patch_default_prop(content)
        with open(target, "w") as f:
            f.write(patched)
        print(f"[OK] Patched {target}")


if __name__ == "__main__":
    main()
