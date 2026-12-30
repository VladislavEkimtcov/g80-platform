# Spec 91: the source index (`index.json` + `index.json.minisig`)

Status: **draft 2, 2026-12-30** (§5 third-party sources, §6 several sources at once; draft 1: 2026-12-13). Contract C2 of the repo split. Producer: a source repo's CI (the default
source is `g80-source`). Consumer: the desktop installer, through `g80card` (`g80card.index`).

## 1. Where a source lives

A source is a base URL, for example `https://<owner>.github.io/g80-source/`. The installer fetches
`<base>index.json` and `<base>index.json.minisig` and verifies the signature (§3) before reading the
index. The default source and its public key ship inside the installer. A source the owner adds is trust
on first use: the installer shows the key's id and the warning *"Apps from this source can change anything
in your car. Only add sources you trust."*; the key is then pinned for that URL.

## 2. `index.json`

UTF-8 JSON, one object:

```json
{
  "format": 1,
  "name": "G80 Apps",
  "maintainer": "...",
  "updated": "2026-12-13T00:00:00Z",
  "packages": [
    {"id": "carplay", "name": "CarPlay", "version": "1.2.0", "type": "app",
     "url": "https://github.com/<o>/g80-app-carplay/releases/download/v1.2.0/carplay-1.2.0.g80pkg",
     "sha256": "<64 hex>", "size": 734003,
     "requires": {"core": ">=1.5.0"}, "cars": ["DH.USA.SOP.10.031"], "media": ["sd"],
     "description": "...", "icon_url": "https://..."}
  ]
}
```

Rules (`g80card.index.parse` refuses an index that breaks one; the whole index, not one entry):
* `format` is `1`; `name` a non-empty string; `packages` a list; `updated` an ISO-8601 UTC time.
* each package: `id` as spec 90 §1 (`g80.core` allowed for type `system`), `version` semver, `type` `app` or
  `system`, `url` an `https://` URL ending in `.g80pkg`, `sha256` 64 lower-case hex, `size` a positive int,
  `requires` / `cars` / `media` as spec 90 §1 (defaults: `{}`, `[]`, `["sd","usb"]`);
  `name`, `description`, `icon_url` (https) optional.
* one entry per (`id`, `version`); several versions of one id are allowed (the installer offers the newest
  whose `requires` holds).
* unknown keys at any level are ignored (forward compatible); a `format` other than 1 is refused with
  "this source needs a newer installer".
* The package file's own `package.json` must agree with its entry (`id`, `version`, `type`); the
  installer checks `size` and `sha256` of the download before opening it.

## 3. Signature

[minisign](https://jedisct1.github.io/minisign/) format, so the stock `minisign -V` verifies it too.

* Public key file (`keys/<name>.pub`, also embedded in the installer):
  `untrusted comment: <text>` then base64 of `"Ed"` + key id (8 bytes) + Ed25519 public key (32 bytes).
* Signature file `index.json.minisig`, four lines:
  1. `untrusted comment: <text>`
  2. base64 of algorithm (2 bytes) + key id (8) + signature (64). Algorithm `ED`: the signature is over
     BLAKE2b-512 of the file (minisign's default); `Ed`: over the file itself. Verifiers accept both;
     our signer writes `ED`.
  3. `trusted comment: <text>` (our signer: `timestamp:<unix> file:index.json`)
  4. base64 of the global signature: Ed25519 over (the 64-byte signature + the trusted comment text after
     `trusted comment: `).
* Verify = key id matches, line-2 signature valid, global signature valid. Any failure: the source is
  shown as "not verified" and none of its packages can be installed.
* The default source's secret key is a CI secret of `g80-source` (`G80_INDEX_SEED`: the 32-byte Ed25519
  seed as 64 hex; the key id is the first 8 bytes of SHA-512 of the public key). It never enters a repo.

## 4. Vectors

`tests/vectors/index/` in g80-platform, made with a **test key** (its seed is in the vectors and must never
sign a real index): `good/` (index + sig + pub), `bad_sig/` (one byte of the index changed after signing),
`wrong_key/`, `unknown_field/` (extra keys: still good), `bad_entry/` (an `http://` URL: refused),
`format2/` (refused, newer installer), plus an `Ed` (not prehashed) signature that must also verify.

`tests/vectors/community/` (same test key) for §5: `good/`, `empty/`, `unknown_field/` parse; `bad_sig/`,
`bad_url/`, `bad_key/`, `listed_twice/`, `format2/` are refused.

## 5. Third-party sources: `community.json`

The default source also publishes `community.json` + `community.json.minisig`, signed with the **default
source's key**: a list of other people's sources that an owner may turn on. Being listed is not a review of
the code, and every installer that shows the list says so. All of them are off until the owner turns one on.

```json
{
  "format": 1,
  "updated": "2026-12-30T00:00:00Z",
  "sources": [
    {"name": "Sam's G80 Apps", "maintainer": "Sam", "url": "https://sam.github.io/my-g80-source/",
     "repo": "https://github.com/sam/g80-app-weather", "pubkey": "<base64 line of the source's .pub>",
     "description": "Weather and a trip notebook."}
  ]
}
```

Rules (`g80card.community.parse` refuses the whole list when one is broken):
* `format` and `updated` as in §2; `sources` a list, which may be empty; unknown keys are ignored.
* `name`, `maintainer` (60 characters) and `description` (200): non-empty, one line.
* `url`: the source's https base address, ending in `/`, no query; listed once (host in any case).
* `repo`: https address where a person can read the source code of the apps.
* `pubkey`: line 2 of the source's `.pub`. **Turning a source on pins this key**, not whatever key the
  address serves that day; a source signed by another key is refused.

A list that cannot be fetched or verified is shown as "could not load"; it never stops an install. Taking a
source off the list does not turn it off for owners who already turned it on. How to get listed:
`g80-source` README.

## 6. Several sources at once

* **A package id belongs to the first source that lists it**, in the order: default source, then added
  sources in the order they were added. Entries for that id in later sources are ignored, whatever their
  version. So no added source can replace `g80.core`, CarPlay or any other app of the default source.
* An app that comes from an added source is shown with that source's name.
* The default source must load. An added source that fails to load or verify is left out and named on the
  card screen, which also says that continuing removes its apps from the card (an install replaces `g80apps/`).
