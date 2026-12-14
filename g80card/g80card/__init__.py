"""g80card: Package (.g80pkg) builder, validator, and cartridge manager (spec 90)."""

from .pkg import (
    PackageError,
    check_package,
    read_package,
    pack_app,
    write_reproducible_zip,
    sha256_bytes,
    sha256_file,
    is_valid_semver,
    is_valid_app_id,
    parse_semver,
)
from .core import CorePackError, pack_core
from .card import (
    CardError,
    bump_upgrade_version_text,
    bump_upgrade_version_file,
    compute_ver_crc_size,
    patch_ver_file,
    card_state,
    format_state,
    install_card,
)

__all__ = [
    "PackageError",
    "CorePackError",
    "CardError",
    "check_package",
    "read_package",
    "pack_app",
    "pack_core",
    "write_reproducible_zip",
    "sha256_bytes",
    "sha256_file",
    "is_valid_semver",
    "is_valid_app_id",
    "parse_semver",
    "bump_upgrade_version_text",
    "bump_upgrade_version_file",
    "compute_ver_crc_size",
    "patch_ver_file",
    "card_state",
    "format_state",
    "install_card",
]
