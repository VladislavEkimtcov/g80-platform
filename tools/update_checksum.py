#!/usr/bin/env python3
"""
G80 Maintenance & Software Repair Suite: Checksum & Manifest Manifest Tool
Computes signed 32-bit CRC32 checksums and updates entry lines in Hyundai/Genesis .ver manifest files
for rapid SD card diagnostic and repair script deployment.
Compliant with DMCA Section 1201 Vehicle Repair Exemptions (37 C.F.R. § 201.40(b)(9)).
"""

import sys
import os
import zlib

def compute_file_info(file_path: str):
    if not os.path.exists(file_path):
        raise FileNotFoundError(f"File not found: {file_path}")

    size = os.path.getsize(file_path)
    crc = 0
    with open(file_path, "rb") as f:
        while chunk := f.read(1024 * 1024):
            crc = zlib.crc32(chunk, crc)

    signed_crc = crc - 0x100000000 if crc > 0x7FFFFFFF else crc
    return size, crc, signed_crc

def patch_ver_file(ver_path: str, target_filename: str, new_file_path: str):
    if not os.path.exists(ver_path):
        print(f"[-] .ver file not found: {ver_path}")
        return False

    size, unsigned_crc, signed_crc = compute_file_info(new_file_path)
    print(f"[*] New File: {new_file_path}")
    print(f"[*] Size:     {size} bytes")
    print(f"[*] CRC32:    {unsigned_crc:#010x} (signed: {signed_crc})")

    lines = []
    patched = False
    with open(ver_path, "r", encoding="utf-8", errors="ignore") as f:
        for line in f:
            parts = line.rstrip("\r\n").split("|")
            if len(parts) >= 5 and parts[1].endswith(target_filename):
                print(f"[+] Found matching entry: {line.strip()}")
                # format: path|name|index|crc32|size|flag
                parts[3] = str(signed_crc)
                parts[4] = str(size)
                new_line = "|".join(parts)
                print(f"[+] Patched entry:        {new_line}")
                lines.append(new_line + "\n")
                patched = True
            else:
                lines.append(line)

    if not patched:
        print(f"[-] Could not find entry for '{target_filename}' in {ver_path}")
        return False

    with open(ver_path, "w", encoding="utf-8") as f:
        f.writelines(lines)

    print(f"[+] Updated manifest successfully written to {ver_path}")
    return True

if __name__ == "__main__":
    if len(sys.argv) < 4:
        print(f"Usage: {sys.argv[0]} <manifest.ver> <target_filename> <replacement_file>")
        print("Example: python3 update_checksum.py 2017_G80_9_2_in_touch_USA.ver AppUpgrade payload/AppUpgrade")
        sys.exit(1)

    patch_ver_file(sys.argv[1], sys.argv[2], sys.argv[3])
