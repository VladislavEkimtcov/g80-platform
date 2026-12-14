# g80card

Python library and CLI (`Python >= 3.9`, standard library only) for building, validating, and installing `.g80pkg` packages onto G80 head-unit SD cards and USB sticks, per [specs/90_packages_and_g80card.md](../specs/90_packages_and_g80card.md).

`g80card/make_cartridge.sh` is the **frozen reference implementation** until the T1.6 parity gate.

## Usage

Run from `g80card/` (or with `PYTHONPATH=g80card`):

```bash
cd g80card
python3 -m g80card pack-app <build-dir> <out.g80pkg> [--version X.Y.Z] [--media sd,usb] [--cars A,B]
python3 -m g80card pack-core <platform-root> <out.g80pkg>
python3 -m g80card check <pkg>
python3 -m g80card install <card-root> [--core <core.g80pkg>] [--arm install|restore|stock] [--update-dir <dir>] [app.g80pkg ...]
python3 -m g80card state <card-root>
```

The package is also importable directly (`import g80card`) for use by the desktop installer.

## Commands

- `pack-app`: Packs an app build directory (containing `app.json`) into a reproducible `<id>-<version>.g80pkg`.
- `pack-core`: Packs `g80.core` from a built `g80-platform` tree (`build/`, `core/install/`, `sdk/python/g80guide/`, `tools/`), running host ELF/NEEDED/lint/listing checks and optional rootfs firmware checks when `G80_FW_DIR/rootfs` exists.
- `check`: Validates a `.g80pkg` against every rule in spec 90 section 1.
- `install`: Replaces `g80apps/` on `<card-root>` with the given app packages, preserving `Documents/` and `.installer/` state, and optionally arms the card (`--arm install|restore|stock`) using `--core`.
- `state`: Prints `state`, `action`, `apps`, `stash`, `root`, and `g80cp_off` lines for `<card-root>`.
