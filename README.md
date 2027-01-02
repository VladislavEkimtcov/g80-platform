# g80-platform

The platform under the G80 Apps installer: the C and Python SDKs, the shell (`AppXMData`), the "Apps" launcher (`g80launcher`) that replaces the SiriusXM Data app on the 2015–2020 Genesis / G80 9.2" head unit, the on-car installer, card format tools, specs, and the QEMU emulator.

**100% native — no dongle, no extra hardware, no dash teardown.** CarPlay and Android Auto (beta) run directly on the factory head unit over the factory USB port, alongside native apps (5.1 Surround, OBD2 Diagnostics, SoundLab, Voice Memo, and more). Install straight to the map SD card in minutes — **manually** with the native macOS or Windows app ([G80 Apps Installer](https://github.com/VladislavEkimtcov/g80-installer)), or **agentically** via the scriptable Python CLI (`python3 -m g80installer install ... --yes`).

No Hyundai or LG files are in this repository — no firmware, no decrypted images, and no OEM keys. Running the emulator (`emulator/g80emu`) requires your own firmware dump, decrypted from an update you are entitled to run on your own vehicle. The decryption key is **not** shipped here; the official updater that comes with that update carries it (and reconstructs it locally, with no online secret — also recoverable from the updater on your own car), so you recover it from your own copy. See [docs/10 §2a](docs/10_firmware_emulation_guide.md#2a-getting-your-own-firmware-dump) for the legal basis (DMCA § 1201 vehicle-repair / interoperability exemption) and the steps.

## Cars it runs on

| Car | Software (SW Info) | Status |
|---|---|---|
| Genesis G80 2017, 9.2" (US) | `DH17MY.USA.SOP.04.031` | the development car; also [reported working](https://github.com/VladislavEkimtcov/g80-app-carplay/issues/2) on a 3.8 AWD Ultimate (`DHAS.P2ALC.NA`, updated from `.04.028` to official `.04.031`, CarPlay + audio relay, 2026-12-31) |
| Hyundai Genesis 3.8 Ultimate 2016, AWD (HTRAC), 9.2" (US) | `DH16MY.USA.SOP.11.031`, model `DHAS.P2ALC.NA` | works, [reported by an owner](https://github.com/VladislavEkimtcov/g80-platform/issues/1#issuecomment-8223490413) on 2026-12-30: system 1.18.0 and CarPlay 1.11.1, put on the map SD card with the Windows installer 0.7.0, no changes needed |
| Hyundai Genesis 2015, 9.2" (US) | `DH.USA.SOP.10.031` | theoretically supported (**not yet road-tested with G80 Apps**): its official `boot.raw` and `rootfs.raw` images are byte-for-byte identical to the 2017 G80's (`DH.USA.SOP.10.031`), and the same hardware/OS base runs daily in the parallel project [OpenDH](https://github.com/Open-DH) |

Both owners give `DH.USA.SOP.10.031` as the software build. A second 2016 owner [road tested](https://github.com/VladislavEkimtcov/g80-platform/issues/1) system 1.21.1 and CarPlay 1.12.1 on 2026-12-30.

### The November 2026 update

G80 Apps works with the official November 2026 navigation update. In the package for the 2017 G80 9.2", every system file is byte-identical to the previous `.031` package (`rootfs`, `boot`, `vr`, `IBOX`, the updater); only the map, the
navigation program and its map library are new. The second 2016 owner above put the update in the car on 2026-12-27 and G80 Apps after that. The 2017 car has not been driven with the new map yet.

The official updater erases the card, so the order is: **1.** the official update, **2.** if you want space on the card, [G80 Map Trimmer](https://github.com/VladislavEkimtcov/G80MapTrimmer), **3.** the
[G80 Apps installer](https://github.com/VladislavEkimtcov/g80-installer).

## Build

Prerequisites on macOS:

```sh
brew install llvm lld
```

Build the sysroot (if missing), C SDK, shell, and launcher, then verify exported symbols:

```sh
./build.sh
```

On the first run, `tools/sysroot/make_sysroot.sh` downloads pinned Ubuntu 12.04 (`precise`) i386 `.deb` packages listed in `tools/sysroot/precise_i386.tsv` from `https://old-releases.ubuntu.com/ubuntu`, verifies each SHA-256, and unpacks them into `tools/sysroot/build/sysroot`.

## Test

Run the host test suite:

```sh
tests/run_host_tests.sh
```

With a firmware dump and QEMU setup, run the emulator end-to-end test:

```sh
tests/emulator_e2e.sh
```

## Layout

| Path | Contents |
|---|---|
| `core/` | Shell (`shell/`), "Apps" launcher (`launcher/`), and on-car installer (`install/`) |
| `sdk/` | C SDK (`c/`) and Python guided-card engine (`python/g80guide/`) |
| `g80card/` | Package and card library + CLI (`pack-app`, `pack-core`, `install`); `make_cartridge.sh` is the frozen parity reference |
| `emulator/` | QEMU test bench (`g80emu`), hardware simulators, guest shims, and `SHIMS.md` |
| `specs/` | Platform contracts and event IDs |
| `docs/` | Head-unit platform documentation and guided-card rules |
| `tools/` | Sysroot builder, cross-toolchain helpers, and card/patch utilities |
| `tests/` | Host test runner and emulator E2E tests |
| `examples/excursion/` | A tested template for an excursion card (a read-only unit survey) and `new_excursion.sh` |
| `third_party/` | Upstream `dbus-1.4.20` public headers |

## Excursions: measuring your own car

An excursion is one prepared SD card or USB drive that asks the car a question only the car can answer: the owner presses Update, follows the screen, and brings the card back with a report. [docs/excursion_cookbook.md](docs/excursion_cookbook.md) explains how to build one (rules, the update path, the card's shape, tests, traps, the write-up) and `examples/excursion/new_excursion.sh` starts one from a tested template. Start there for an earlier model year or another vehicle.

## License

MIT — see [LICENSE](LICENSE).

`third_party/dbus-1.4.20/` keeps its upstream AFL 2.1 / GPL v2+ license.
