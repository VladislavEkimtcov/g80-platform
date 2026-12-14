# Spec 90: packages (`.g80pkg`) and the `g80card` library

Status: **draft 1, 2026-12-13.** Contract C1 (package) and the desktop half of C4 (card layout + arming) of
the repo split. `g80card` replaces `g80card/make_cartridge.sh` (kept, frozen, as the parity reference until
the T1.6 gate). Card layout, `STATE` and the car-side disarm: spec 70 §3-4 (unchanged).

## 1. Package file `<id>-<version>.g80pkg`

A zip (stored or deflated), readable by the Windows and macOS built-in unzip:

```
package.json
icon.png              optional (apps: a copy of the app's data/icon.png when it has one)
payload/...           type app:    becomes g80apps/<id>/ on the card
                      type system: the core bundle (§2)
```

`package.json` (UTF-8, one object; unknown keys are kept and ignored):

| key | type | rule |
|---|---|---|
| `format` | int | `1` |
| `id` | str | `[a-z][a-z0-9_]{0,30}` for apps (= the folder name = `app.json` id); `g80.core` for the core |
| `name` | str | shown to the owner |
| `version` | str | semver `MAJOR.MINOR.PATCH`; an app whose `app.json` version is an integer N packs as `N.0.0` unless `--version` is given |
| `type` | str | `app` or `system` |
| `requires` | obj | `{"core": ">=1.5.0"}` (optional; only `>=` is defined) |
| `cars` | list | software builds it was tested on, e.g. `["DH.USA.SOP.10.031"]` (a warning in the installer, never a refusal) |
| `media` | list | where it may live: `["sd"]` or `["sd","usb"]` (default `["sd","usb"]`) |
| `size_kb` | int | sum of the payload file sizes, rounded up |
| `min_free_mb` | int | from `app.json` (default 0) |
| `description`, `maintainer`, `homepage` | str | optional |
| `files` | obj | `{"payload/<path>": "<sha256>", ...}` for every payload file |

Rules, checked by `g80card` when packing **and** when reading a package (a bad package changes nothing):
* entry names: ASCII, `/`-separated, no leading `/`, no `..` component, no empty component, no backslash,
  no name starting with `._`, total path on the card under 200 characters;
* only regular files (no symlinks, no directories needing special modes);
* every payload file listed in `files` with the right sha256, and nothing else in the zip but
  `package.json`, `icon.png` and `payload/`;
* zips are made reproducible: entries sorted by name, timestamp 1980-01-01 00:00:00, external attributes
  `0o100755` for files whose source was executable, else `0o100644`.

What an app build folder contributes (the frozen builder's filter): every regular file except paths with a
component `obj` or ending `.dSYM`, files ending `.o`, names starting with `.`, and anything under `save/`.

## 2. The core bundle (`g80.core`, type `system`)

`payload/` of the core package:

```
payload/AppUpgrade                 the on-car installer (core/install/AppUpgrade)
payload/installer/manifest.install the three manifests the frozen builder writes for ACTION install,
payload/installer/manifest.restore   restore and stock (spec 70 §4, known_versions.txt)
payload/installer/manifest.stock
payload/installer/payload/...      AppXMData + the three icon PNGs (make_icon.py)
payload/installer/tree/launcher/... launcher binary, VERSION, assets/
payload/installer/launcher.list    cardgen.py listing of tree/launcher
payload/installer/guide/...        guide.py + x15_guide/osd/ask/common
payload/installer/tools/qm_patch.py
```

`version` = the launcher's `VERSION`. `package.json` also carries `"shell": "<SHELL_VERSION>"` and
`"launcher": "<VERSION>"` (the arm line of `STATE` uses them).

## 3. Operations

`python3 -m g80card <command> ...` (Python >= 3.9, standard library only; the desktop installer imports the
same functions).

* `pack-app <build-dir> <out.g80pkg> [--version X.Y.Z] [--media sd,usb] [--cars A,B]`
* `pack-core <platform-root> <out.g80pkg>`: from `build/` (shell `AppXMData`, `launcher/`), `core/install/`,
  `sdk/python/g80guide/`, `tools/`. The host checks of the frozen builder §3 (i386 ELF, NEEDED, versions,
  py26 lint of the guide, AppUpgrade `bash -n`, the launcher listing verifies, SELFTEST line present).
  The FACTORY / PATCHED checks against an unpacked firmware run when `G80_FW_DIR` (or the frozen default)
  holds the rootfs and are reported as skipped otherwise.
* `check <pkg>`: §1 rules; exit 0/1.
* `install <card-root> [--core <core.g80pkg>] [--arm install|restore|stock] [--update-dir <dir>] [app.g80pkg ...]`:
  exactly the frozen builder's sections 0, 2 (staging the given packages), 4 (the `g80apps/` swap) and 5
  (arm), with the same refusals and warnings, with these mappings:
  * the card gets exactly the given apps (the swap replaces `g80apps/` as a whole, as now);
  * `--arm` needs `--core`; the `.installer/` contents for action A are `installer/manifest.A` as `manifest`,
    plus `payload/` (not for stock), `tree/` + `launcher.list` (install only), `guide/`, `tools/`;
    `AppUpgrade` at the root comes from `payload/AppUpgrade`;
  * without `--arm`, an earlier arm's `.installer/` payload is carried across unchanged (frozen §4);
  * root files when the card has nothing to stash (a blank USB stick): from `--update-dir` or
    `$G80_UPDATE_DIR` when given (the frozen builder's way); otherwise from our own templates
    (`g80card/templates.py`, T1.3): a minimal `.lge.upgrade.xml` (`upgrade-mode`, `build-date`, `version`,
    `versionCountry`, CRLF) with the core package's SUPPORTED build and date, and a minimal `.ver` in the
    factory line format; the arm step bumps the version and fills in the CRCs as for any card. Emulator
    2026-12-14: UISM gives such a stick `Compare Result:[3]`, the same as the factory files;
  * no build step, no eject (the caller ejects; the desktop app does its own verify + eject).
* `state <card-root>`: one `key value` line each: `state`, `action`, `apps`, `stash`, `root`, `g80cp_off`.

## 4. Parity with the frozen builder (until T1.6)

For the same inputs (a fixture card, the same `build/` outputs, the same update folder) the card tree after
`pack-core` + `pack-app` + `install` equals the tree after `make_cartridge.sh --no-build --no-eject`, file by
file (sha256), except the `armed <date> ...` line of `STATE`. Cases: first arm of a card with root files,
for each action; re-arm (stash kept); a half-disarmed card re-armed (a stash file back at the root);
a plain rebuild of an armed card (no `--arm`); a card with nothing to stash; `stock` then `install`
(`g80cp_off` written, then removed); the refusals (magic card, our AppUpgrade at the root with no STATE,
two `.ver`).

Runner: `G80_PARITY=1 g80card/tests/parity.sh` (about 10 min; SKIPs without a build or the firmware).
First run 2026-12-13: 12/12 cases equal, no g80card change needed. Found on the way: the frozen script
aborts (after the `g80apps/` swap) when re-arming a card whose STATE has no `stash` lines (a card that
had nothing at its root): `grep '^stash '` exits 1 under `set -e`. g80card re-arms such a card normally.

## 5. Vectors

`tests/vectors/pkg/`: good and bad packages (each §1 rule broken once) with the expected `check` verdict.
`tests/vectors/cards/<case>/{before,after}/` + `args.txt`: card trees made by `g80card install` from
synthetic inputs (a fake core bundle of small text files, fake apps), so CI runs them with no firmware.
The `.lge.upgrade.xml` and `.ver` there are synthetic: the same line formats, made-up contents.
