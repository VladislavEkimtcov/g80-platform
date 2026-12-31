# 70. Jukebox storage, deposition, and removal mechanisms

Status: 2026-12-31. Grounded in the shipped firmware source/binaries (**[S]**) under `rootfs/usr/src/debug/`,
`rootfs/etc/`, and `rootfs/usr/share/`, plus one partition-table/usage measurement on a 2017 G80 (**[M]**).
Target use case: adding a **Store to Jukebox** / **Remove from Jukebox** menu option in
`g80-app-surround` so albums can live on the internal SSD while a smaller SD card is used in the dash slot.

## 1. Summary and recommendation

The Jukebox lives on **`/dev/sda10`**, a **29 GB ext4** partition mounted read-write at **`/usr_data`**
(**~27 GB available** to user `meego` when empty **[M]**).

For storing Surround albums on the internal SSD:

* **Do not write to `/usr_data/media/`.** Both OEM indexers watch `/usr_data/media`. They ignore `.ac3` and
  `.dts`, so Surround audio will not appear in OEM Jukebox Audio, **but** both indexers match `.jpg`, so
  every album's `cover.jpg` and `thumb.jpg` would be indexed into Jukebox Photos and cached as thumbnails.
* **Do not use `/usr_data/surround/` without an installer change.** `/usr_data` is owned by `root`, and
  `/etc/sudoers` grants `meego` no `mkdir` or `chown` rule.
* **Recommended path: `/usr_data/g80/store/<app-id>/` (e.g. `/usr_data/g80/store/surround/<Artist> - <Album>/`).**
  The Apps installer already creates `/usr_data/g80` owned `meego:meego` (mode `755`). Writing under the
  shared platform store root (`specs/70_cartridge.md` §1, `sdk/c/g80_jukebox.h`, `specs/20_sdk.md` §10)
  requires zero changes to the shell, launcher, installer, rootfs, or `sudoers`; stays completely invisible
  to OEM Tracker, Gracenote, `AppMediaPlayer`, and CarPlay's Jukebox tile logic; and survives card swaps,
  app updates, launcher **Wipe data** / **Uninstall**, and OEM firmware upgrades.
* **Major caveat for all `/usr_data` paths:** OEM **Format Jukebox** and **Factory Reset** both call
  `FileManagerThread::FormatDisc("/usr_data")`, which deletes **everything** under `/usr_data` except a
  hardcoded allowlist of OEM directories. Neither `/usr_data/g80` nor any `/usr_data/g80/store/` folder
  is on that allowlist, so both actions wipe them.

## 2. Partition, mount, permissions, and lifecycle

| Property | Value | Source |
| :-- | :-- | :-- |
| Device / mount | `/dev/sda10` → `/usr_data` | [S] `etc/fstab` |
| Filesystem / options | `ext4`, `rw,noatime,barrier=1,data=ordered` (no `noexec`) | [S] `etc/fstab`, [M] |
| Capacity (empty Jukebox) | `29G` total, `172M` used, **`27G` avail** (`1%`; ~5% / ~1.45 GiB ext4 root reserve) | [M] `df -h` |
| OEM reserved margin | `JUKEBOX_SYSTEM_DISC_SPACE = 1,737,420,800` bytes (~1.62 GiB) subtracted from reported total | [S] `LGE_Media_Controller/src/filemanager/filemanager.cpp:30,2931` |
| Ownership of `/usr_data` | `root` | [S] `specs/00_common.md` |
| Ownership of `/usr_data/g80` | `meego:meego`, mode `755` (created by the Apps installer) | [S] `core/install/AppUpgrade` |
| Ownership of `/usr_data/media` | Not directly measured; OEM `meego` apps write to it directly with `QFile` (no `sudo`) | [S] `filemanager.cpp:1879-1936` |
| Boot check | `e2fsck -y /dev/sda10` on every boot (`e2fsck -f -y` after a watchdog reset) | [S] `etc/rc.d/rc.sysinit:57,62` |
| OEM firmware upgrade | Runs `tune2fs -c 0 -i 0 /dev/sda10` and `FITRIM` only; does **not** erase `/usr_data` | [S] `DHAVN_Upgrade/src/modules/partition/partition_updater.cpp:177,256` |

`/etc/sudoers` allows `meego` (NOPASSWD) only: `/app/bin/AppUpgrade`, `/tmp/AppUpgrade`, `/bin/cp`,
`/bin/date`, `/sbin/hwclock`, `/etc/init.d/sysklogd`, `/sbin/ifconfig`, `/bin/mount`, `/bin/umount`,
`/usr/sbin/dmidecode`, and `/usr/bin/trim_ssd`. An app running as `meego` therefore cannot create new
top-level directories directly inside `/usr_data`, whereas it can freely create and manage subdirectories
inside `/usr_data/g80/`.

Note that `ext4` on kernel 2.6.37 has no birth time in `stat(2)`: `st_ctime` changes on `chmod`, `rename`,
or metadata updates, unlike on FAT where the kernel surfaces the directory creation timestamp as `st_ctime`.

## 3. OEM directory layout and indexers

### 3.1 Directories

The OEM codebase uses the following layout under `/usr_data` (**[S]** `filemanager.cpp:31-36`,
`DHAVN_AppFileManager_CStateManager.cpp:31-34`, `DHAVN_AppMediaPlayer_ListModel.h:11`):

```
/usr_data/
  lost+found/
  media/                  ← root scanned by BOTH OEM indexers
    Music/                ← JUKEBOX_ROOT in AppMediaPlayer (AppFileManager copies music to /usr_data/media instead)
    Video/                ← AppFileManagerJukeVideoPath
    Picture/              ← AppFileManagerJukePicturePath (DEFAULT_JUKEBOX_PATH in EnginePhoto)
  .photo_thumbnails/      ← subtracted from used space when used < 10 GiB (legacy path)
  thumbnails/             ← subtracted from used space when used < 10 GiB (legacy path)
```

Notice the OEM inconsistency: `AppFileManager` sets `AppFileManagerJukeAudioPath = "/usr_data/media"` when
copying music from USB, whereas `AppMediaPlayer` defines `JUKEBOX_ROOT = "/usr_data/media/Music"` for
listing, copy-playing-track, and playlists.

Active photo thumbnails are stored outside `/usr_data`, under
`/app/tracker/.thumbnails/photo_thumbnails/jb/` (`.jpg`) and
`/app/tracker/.thumbnails/pic_list_thumbnails/jb/` (`.png`), keyed by lowercase hex MD5 of the UTF-8
`file:///usr_data/media/Picture/...` URI (**[S]** `filemanager.cpp:39-48,878-921`).

### 3.2 Two indexers (both scoped to `/usr_data/media`)

1. **`DHAVN_TrackerAbstractor` (`CDirTreeThread`)** **[S]**
   * Source: `DHAVN_TrackerAbstractor/src/DHAVN_DirTreeProvider.cpp`.
   * Mount path for `eJukeBox`: hardcoded to `"/usr_data/media"` (`:1747-1748`).
   * Cache file: `/app/data/TrackerAbs/jukebox_fs.txt` (`gScanResult_JukeBox_path`, `:18`), format version
     `gTA_VERSION = "2013.05.08.02"`.
   * Limits: directory depth `DT_DIR_DEPTH_LIMIT = 20` (`:13`); file cap `DT_DIR_MEDIA_LIMIT = 6000` applies
     only to USB, not Jukebox (`:14,2215`).
   * Ignored dirs: `po`, `CVS`, `core-dumps`, `lost+found`, `/media/sdcard`, `$RECYCLE.BIN` (`:505`).
   * Extension lists (`:495-501`, case-insensitive):
     * Audio: `.m4a`, `.mp3`, `.oga`, `.ogg`, `.wav`, `.wma` (plus `.asf` after MediaInfo stream check)
     * Video: `.avi`, `.divx`, `.m2ts`, `.m4v`, `.mkv`, `.mp4`, `.mpg`, `.mpeg`, `.ps`, `.tp`, `.ts`, `.vod`, `.wmv` (plus `.asf`)
     * Photo: `.bmp`, `.gif`, **`.jpg`**, `.jpeg`, `.png`, `.tif`, `.tiff`
     * **`.ac3` and `.dts` are not listed** and are skipped (`:2213`).
2. **Tracker (`tracker-miner-fs` + `DHAVN_TrackerExtractorPlugin`)** **[S]**
   * Autostart: `/etc/xdg/autostart/DHAVN_TrackerExtractorPlugin.desktop`.
   * Effective config: `/usr/share/glib-2.0/schemas/dhavn-tracker.gschema.override`:
     * `index-recursive-directories=[ '/usr_data/media' ]` (`:40`)
     * `index-single-directories=[]` (`:41`)
     * `initial-sleep=5`, `sched-idle='always'` (`:28,31`)
     * `ignored-directories=[ 'po', 'CVS', 'core-dumps', 'lost+found', '/media/sdcard', '*RECYCLE.BIN', 'Hidden_' ]` (`:43`)
     * `ignored-files` (reversed semantics in DHAVN Tracker — acts as an **allowlist**): includes `.mp3`,
       `.ogg`, `.wma`, `.flac`, `.m4a`, `.oga`, `.wav`, video formats, and **`.jpg`/`.jpeg`/`.png`/`.bmp`/`.gif`/`.tif`/`.tiff`**;
       does **not** include `.ac3` or `.dts` (`:45`).
3. **Gracenote (`DHAVN_GracenotePluginProcess`)** **[S]**
   * Queries and deletes rows matching `FilePath like '/usr_data/media/%'`
     (`DHAVN_GracenoteFileHandling.cpp:342,422`, `DHAVN_TrackerQuery.cpp:475,641`).

Everything outside `/usr_data/media/` is invisible to all three subsystems.

### 3.3 Availability events and Home > Media tile

When `CDirTreeThread` finishes scanning (or reads `jukebox_fs.txt`), it emits `MediaFileFound`, which flows:

```
CDirTreeThread::NotifyMediaFileFound (eJukeBox, audio/video/photo booleans)
  → AppMediaPlayer_EngineMain::notifyEnableMedia (MEDIA_SOURCE_JUKEBOX)
      sends EVT_JUKEBOX_ENABLED (901) to APP_UI_MANAGER (DISPLAY_COMMON)
  → UIStateManagerDaemon (OnHandleJukeboxEnabled / CheckMediaStatus)
      sends EVT_MEDIA_ENABLED (900) to AppHomeMenu (byte 28 = bJukeboxAudio)
  → AppHomeMenu shows/hides the Jukebox Music tile
```

If `bJukeboxAudio` ever becomes `1` (because a supported audio file like `.mp3` was placed in
`/usr_data/media/`), CarPlay's Jukebox tile replacement yields the tile back to the OEM Jukebox player.
Placing files outside `/usr_data/media/` never flips `bJukeboxAudio`, `bJukeboxVideo`, or `bJukeboxPhoto`.

## 4. OEM file deposition mechanisms

Both `AppFileManager` (`CStateManager`) and `AppMediaPlayer` (`CListModel`) go through the same helper and
worker thread (**[S]**):

```
AppFileManager (CopySelectedItems / CopyMusicFilesByPathList)
  or AppMediaPlayer (CListModel::copyPlayingSongToJukebox → JUKEBOX_ROOT)
  → FileOperationsHelper::copy(fileList, targetFolder, typemode, volumeType)
  → USBController::CopyFileList(...)          (LGE_Media_Controller)
  → FileManagerThread::CopyFileFolderList()   (background QThread)
  → FileManagerThread::CopyFile_Impl()
```

Key behaviors in `FileManagerThread` (`LGE_Media_Controller/src/filemanager/filemanager.cpp`):

* **Extension filter (`:696-700,1767-1827`):** `m_tMusicFmtList`, `m_tMovieFmtList`, `m_tImageFmtList`, and
  `m_pGPlayer->IsFileSupported()` / `IsImageSupported()`. Only OEM-supported formats are copied.
* **Free-space check (`CheckAvailDiscSize`, `:2132-2156`):** Calls `UpdateStorage()` (which uses
  `statfs("/usr_data")` for `f_bavail * f_bsize`), and aborts with `eMP_LESS_SPACE_ERROR` if
  `m_nTotalFileSpace >= nAvailSpace`. Checked only once upfront before the copy loop begins.
* **Atomic-style temp file (`CopyFile_Impl`, `:1742-1962`):**
  1. Computes `MD5(strDstFile.toUtf8()).toHex()` in the destination directory as a temp filename.
  2. Reads/writes in **256 KB** chunks (`COPY_IMPL_READ = 256 * 1024`).
  3. Throttles with `usleep(20000 * m_nCopySpeed)`; default `FM_SLOW_COPY_SPEED = 10` (`filemanager.h:23`),
     i.e. **200 ms per 256 KB (~1.25 MB/s)** to avoid starving the Atom CPU / playback / UI
     (`SYSTEM_NORMAL_COPY_SPEED` is commented out in `usbcontroller.cpp:778-781`).
  4. Verifies `nTotalRead == tSrcFile.size()`.
  5. Removes any existing target on overwrite, renames temp file to `strDstFile`, then calls `flush()` /
     `close()` (note the OEM ordering defect: `rename()` happens before `flush()`/`close()`, and without
     `fsync()`). On error or cancel, unlinks the temp file.
* **Progress & post-copy notifications:**
  * Status bar OSD via `OSDWriter::SendOSD("@STA^COPY^1")` / `"@STA^COPY^0"` and completion toast
    `STR_MEDIA_MNG_COPY_COMPLETED`.
  * D-Bus `SetFileCopyStatus(status, progress)` on `com.dhavn.mostmanager.qtdbus` path `/jukebox` (status
    bytes `0x00` ready, `0x01` copying, `0x02` complete, `0x03` lock, `0xFF` error) to inform the i-BOX.
  * When `AppFileManager` finishes (`CStateManager::onFileSystemChanged`, `:2713-2722`), it sends
    `EVT_POST_EVENT` with command `EVT_MAX + 1002` and `ETrackerAbstarctor_VolumeType = eJukeBox` from
    `APP_FMGR` to `APP_AVP`. `AppMediaPlayer` responds (`CListModel::onFileSystemChanged`, `:5443-5451`)
    by clearing the category cache and calling `requestTrackerAbsRescan(eJukeBox)`.
* **Single-file synchronous path:** `FileOperationsHelper::saveFileSynchronously()` (`:1082-1144`) uses
  `QFile::copy` alternating `saveframe1`/`saveframe2` (used for Settings wallpaper; redirected to
  `/home/meego/saveframe` in current firmware).

## 5. OEM file removal mechanisms

### 5.1 Targeted deletion

`FileOperationsHelper::deleteFiles()` → `USBController::DeleteFileList()` →
`FileManagerThread::DeleteFileFolder_Impl()` (`filemanager.cpp:804-875`):

* For directories, recursively lists entries (`AllEntries | Hidden | NoDotAndDotDot`), calls `QFile::remove()`
  on each file, then `rmdir()` on the directory.
* For individual files, calls `QFile::remove()` and then `DeleteImageThumbnail_Impl()` (`:878-921`), which
  deletes the matching MD5 thumbnails from `/app/tracker/.thumbnails/{photo_thumbnails,pic_list_thumbnails}/jb/`
  only for `file:///usr_data/media/Picture/` paths (skipped for `FC_COPY_MUSIC` and `FC_COPY_VIDEO`).
* `AppFileManager` then emits the same `EVT_MAX + 1002` post-event so `AppMediaPlayer` clears its cache and
  rescans `/usr_data/media`.

### 5.2 Format Jukebox (wipes `/usr_data/g80`!)

Triggered by **Settings → System → Jukebox Info → Format** (`DHAVN_AppSettings_System_FormatRequestPopUp.qml:45`
→ `AppSettings_System_JukeBoxInfo::InitiateJukeBoxFormat()` → `USBController::StartDiscFormat("/usr_data")`)
or from `AppMediaPlayer` (`CListModel::startJukeBoxFormat()`, `:5412-5427`).

`FileManagerThread::FormatDisc("/usr_data")` (`filemanager.cpp:1651-1740`):

1. Calls `m_pTrackerAbstractor->RemoveJBScanResultFile()`, deleting `/app/data/TrackerAbs/jukebox_fs.txt`.
2. Enumerates **all** entries in `/usr_data` (including hidden files) and recursively deletes every file and
   directory **except** this hardcoded allowlist:
   * `/usr_data/lost+found`
   * `/usr_data/media`, `/usr_data/media/Music`, `/usr_data/media/Video`, `/usr_data/media/Picture`
   * `/usr_data/.photo_thumbnails`, `/usr_data/.photo_thumbnails/{usb1,usb2,jb}` (constants point at `/app/tracker/.thumbnails/...`)
   * `/usr_data/thumbnails`, `/usr_data/thumbnails/{usb1,usb2,jb}` (constants point at `/app/tracker/.thumbnails/...`)
   *(In the shipped code, the eight thumbnail constants at `filemanager.cpp:39-48` actually start with
   `/app/tracker/.thumbnails/...`, so they never match paths under `/usr_data` — everything except
   `lost+found` and the four `media` directories is deleted.)*
3. Runs `system("sync")`.

**Consequence:** pressing **Format Jukebox** in OEM Settings deletes `/usr_data/g80` (the launcher, logs,
state, and any stored app data under `/usr_data/g80/store/`).

### 5.3 Factory Reset (also wipes `/usr_data/g80`!)

On `EVT_FACTORY_RESET_REQUEST`, `AppMediaPlayer_EngineMain` (`:2006-2031`) calls
`AppMediaPlayer_EngineAudio::deleteUserData()` (`:5893-5903`), which invokes
`StartDiscFormat("/usr_data")`, followed by `CTrackerAbstractor::FactoryReset()` (removes scan result files
for Jukebox, USB1, USB2 and issues `eRemoveAllMediaDataFromVolumeQuery_Id = 103` to drop media rows from
Tracker). Same `/usr_data/g80` wipe applies.

### 5.4 Capacity reporting

`AppSettings_System_JukeBoxInfo::UpdateInfo()` and `AppMediaPlayer` call:

* `GetTotalDiscSpace("/usr_data")`: `statfs("/usr_data").f_blocks * f_bsize - 1,737,420,800`.
* `GetTotalUsedDiscSpace("/usr_data")` (`filemanager.cpp:354-404`): computes `total - avail`; if `< 10 GiB`,
  adds `lost+found`, `.photo_thumbnails`, and `thumbnails` back into `avail` (so they do not count as used).
  If the resulting used space is `< 10 MiB`, falls back to `GetAllFileSize("/usr_data")` (returns 32-bit `int`).

Any files written under `/usr_data/g80/store/` **automatically show up** as used space in OEM Settings'
Jukebox Info screen because `statfs` counts the whole `/usr_data` partition.

## 6. Candidate storage paths compared

| Path | Writable by `meego` today | Indexed by OEM Tracker / Gracenote | Pollutes Jukebox Photos (`cover.jpg`) | Flips `bJukeboxAudio` / affects CarPlay tile | Survives card swap & app Wipe/Uninstall | Wiped by Format Jukebox / Factory Reset |
| :-- | :--: | :--: | :--: | :--: | :--: | :--: |
| `/usr_data/media/Music/` | Likely [S] | Yes | **Yes** | No (`.ac3`/`.dts` ignored) | Yes | Yes |
| `/usr_data/surround/` | **No** (`/usr_data` is `root`) | No | No | No | Yes | Yes |
| **`/usr_data/g80/store/<app-id>/`** | **Yes** (`meego:meego 755`) | **No** | **No** | **No** | **Yes** | Yes |
| `/usr_data/g80/apps/surround/` | Yes | No | No | No | Yes (deprecated legacy path, Spec 70 §7) | Yes |

## 7. "Store in Jukebox" in `g80-app-surround`

Built in Surround 0.12.0 (emulator-tested; not yet in a car). 7.1 to 7.3 are the protocol, 7.4 what the app does.

The platform provides a reusable C SDK implementation of these protocols in `sdk/c/g80_jukebox.h` /
`sdk/c/g80_jukebox.c` (see `specs/20_sdk.md` §10).

### 7.1 Layout and storage budget

Mirror the existing card structure verbatim:

```
/usr_data/g80/store/surround/<Artist> - <Album>/
  NN Title.ac3 | .dts
  album.json
  cover.jpg
  thumb.jpg
  flow.bin
```

Approximate capacities inside ~25 GiB usable (keeping ~2 GiB headroom above empty space):

| Format | Bitrate | MB / hour | ~25 GiB capacity |
| :-- | :-- | :-- | :-- |
| AC-3 5.1 (DVD-Video max, current Surround default) | 448 kbit/s | ~200 MB/h | ~125 hours |
| AC-3 5.1 (Blu-ray max) | 640 kbit/s | ~288 MB/h | ~86 hours |
| DTS 5.1 | 1509.75 kbit/s | ~679 MB/h | ~36 hours |

### 7.2 Safe copy (deposition) protocol

Unlike OEM `CopyFile_Impl` (which calls `rename()` before `flush()`/`close()` and only checks free space once):

1. **Pre-flight space check:** sum the album folder size and verify `statvfs("/usr_data")` free bytes
   (`f_bavail * f_frsize`) minus album size leaves at least **2 GiB** free (above the ~1.62 GiB OEM reserve and
   leaving room for `/usr_data/g80/log/` and launcher state).
2. **Stage in a hidden directory:** copy into `/usr_data/g80/store/surround/.tmp-<sanitized-name>-<pid>/`.
   `sr_lib.c` ignores entries starting with `.`, so a power cut or card pull never exposes a partial album.
   `g80_jukebox_cleanup` deletes what is left of `.tmp-*`, `.trash-*` and `.old-*`, but not while another process
   of the app copies (a lock on the store folder), and first puts back an album whose replacement was cut short.
3. **Chunked background copy:** 256 KB chunks in a process of its own, at the lowest CPU and disk priority, 100 ms
   apart while music plays and 4 ms otherwise. In the emulator an album of 133 MB took 55 s and 5 s.
4. **Durability order:** verify byte count == source `st_size`, call `os.fsync(dst_fd)`, close, then after
   all files in the album succeed, `fsync` the staging directory, atomically `os.rename()` the staging
   directory to `<Artist> - <Album>`, and `fsync` `/usr_data/g80/store/surround/`.
5. **Card pull / cancel:** stop cleanly, unlink the `.tmp-*` folder if still mounted, and never leave a
   half-written album. Note that if the user cancels a copy or pulls the card mid-copy, playback of other
   already-stored Jukebox albums is unaffected on the next card.

### 7.3 Safe removal protocol

Mirror `core/launcher/appop.c` (implemented by `g80_jukebox_remove`):

1. Stop playback if the currently playing track is inside the album being removed.
2. Atomically `os.rename()` `<Artist> - <Album>` to `.trash-<name>-<pid>` inside `/usr_data/g80/store/surround/`.
3. Recursively unlink `.trash-<name>-<pid>` (no symlink following) and `fsync` the parent directory.
4. Also clear any leftover `.trash-*` on next service start so a power cut during deletion recovers cleanly.

### 7.4 Integration points in `g80-app-surround`

* **Who copies:** the small C program `bin/surround-store` (it uses the SDK), one job at a time, started by the
  service (`sr_store.py`), so a copy goes on when the screen is closed. The end of its stdin means cancel, so it
  also stops, and cleans up, when the service dies or the card is pulled.
* **One album, two places:** an album on the card and in the Jukebox is shown once, and the **card's copy** is
  used: it is the one with the newest tags. The list, the album page and the side menu say what is in the
  Jukebox. A song missing at the place it was listed is looked for in the other places by folder and file name,
  so a queue survives a change of cards.
* **Removing** an album that is not on the card in the slot asks twice.
* **"New" sort order:** `st_ctime` on ext4 changes with every rename, so the stored folder's **mtime** is set to the
  time the album was put on the card. An old album does not come to the top of New by being stored.
* **Tags:** the card's `Surround/tags.json` stays with the card, so the album's part of it is written into the
  stored folder as `tags.json`, in the staging folder (`prepare` in the SDK).
* **File names** on the card are cp949 bytes, not always UTF-8. The stored folder has the clean UTF-8 name, the files
  keep the bytes `readdir` gives, and a file the mount cannot open by its name is opened by its short name.
* **Card-pull behavior:** while playing a file under `/usr_data/g80/store/surround/`, audio reads no longer touch
  the SD card, though the launcher still stops the app and its service when the card hosting
  `g80apps/surround` is removed (Spec 30 §5 / §10). Swapping to a smaller card that still carries
  `g80apps/surround` retains the full Jukebox collection.
* **Spec 70 §1 note:** `specs/70_cartridge.md` §1 documents this controlled exception for explicit,
  user-triggered, free-space-capped app storage under `/usr_data/g80/store/<app-id>/`.
* **Emulator testing:** `g80emu` already mounts `/dev/sda10` at `/usr_data` (`ext4`, 29 GB image in
  `emulator/lib/mkdisk.py:42`), so copy, space-guard, power-cut recovery, removal, and Format Jukebox
  interaction can all be tested end-to-end in the emulator before touching a car.
