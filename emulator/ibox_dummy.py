#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""ibox_dummy.py — Authentic Android 2.3.4 Gingerbread simulation of the Genesis G80 iBox ECU.

Simulates the Freescale i.MX53 ARD telematics unit (Android 2.3.4 Gingerbread,
API Level 10, kernel 2.6.35.3-02078) answering over TCP ADB on port 31594 (and 5555).

Modes:
  --state adb-open  (default) Full ADB daemon responding to A_CNXN and executing
                    read-only diagnostic shell queries with authentic OEM responses.
  --state closed    Closes incoming connections or replies with RST (stock unmodded iBox).
  --state silent    Accepts and hangs / drops packets.
  --selftest        Self-test harness verifying ADB handshake & command streaming.

Python 2.6 through 3.x compatible.
"""
import os
import socket
import struct
import sys
import threading
import time

A_SYNC = 0x434e5953
A_CNXN = 0x4e584e43
A_OPEN = 0x4e45504f
A_OKAY = 0x59414b4f
A_CLSE = 0x45534c43
A_WRTE = 0x45545257
A_AUTH = 0x48545541

A_VERSION = 0x01000000
A_MAXDATA = 4096

BUILD_PROP_LINES = [
    ("ro.build.id", "E400"),
    ("ro.build.display.id", "pr_dh_na-eng 2.3.4 E400 eng.vmadmin.20230627.091217 test-keys"),
    ("ro.build.version.incremental", "eng.vmadmin.20230627.091217"),
    ("ro.build.version.sdk", "10"),
    ("ro.build.version.codename", "REL"),
    ("ro.build.version.release", "2.3.4"),
    ("ro.build.date", "Tue Jun 27 09:12:42 KST 2023"),
    ("ro.build.date.utc", "1687824762"),
    ("ro.build.date.releaze", "20230627.091242"),
    ("ro.build.type", "eng"),
    ("ro.build.user", "vmadmin"),
    ("ro.build.host", "KRDMAPF04R"),
    ("ro.build.tags", "test-keys"),
    ("ro.product.model", "pr_dh_na"),
    ("ro.product.brand", "freescale"),
    ("ro.product.name", "pr_dh_na"),
    ("ro.product.device", "imx53_ard"),
    ("ro.product.board", "ARD"),
    ("ro.product.cpu.abi", "armeabi-v7a"),
    ("ro.product.cpu.abi2", "armeabi"),
    ("ro.product.manufacturer", "hyundai"),
    ("ro.product.locale.language", "en"),
    ("ro.product.locale.region", "US"),
    ("ro.wifi.channels", ""),
    ("ro.board.platform", "imx5x"),
    ("ro.build.product", "PR.DH.USA.E400.230627"),
    ("ro.build.description", "PR.DH.NA.E400.230627"),
    ("ro.build.fingerprint", "freescale/pr_dh_na/imx53_ard:2.3.4/E400/eng.vmadmin.20230627.091217:eng/test-keys"),
    ("ro.fastboot", "1"),
    ("persist.sys.timezone", "America/New_York"),
    ("ro.telephony.default_network", "4"),
    ("persist.sys.language", "en"),
    ("persist.sys.country", "US"),
    ("ro.sf.lcd_density", "240"),
    ("ro.hkmc.update.componentname", "com.hkmc.system.app.swupdate/.UpdateModeActivity"),
    ("dalvik.vm.heapsize", "48m"),
    ("dalvik.vm.checkjni", "false"),
    ("ro.kernel.android.checkjni", "1"),
    ("ro.setupwizard.mode", "OPTIONAL"),
    ("net.bt.name", "Android"),
    ("dalvik.vm.stack-trace-file", "/data/anr/traces.txt"),
    ("ro.product.isConnected.version", "0"),
    ("ro.product.isGenesis.version", "0"),
    ("ro.secure", "0"),
    ("ro.allow.mock.location", "1"),
    ("ro.debuggable", "1"),
    ("persist.service.adb.enable", "1"),
    ("service.adb.tcp.port", "31594"),
    ("persist.adb.tcp.port", "31594"),
    ("init.svc.adbd", "running"),
    ("init.svc.servicemanager", "running"),
    ("init.svc.vold", "running"),
    ("init.svc.netd", "running"),
    ("init.svc.debuggerd", "running"),
    ("init.svc.ril-daemon", "running"),
    ("init.svc.zygote", "running"),
    ("init.svc.media", "running"),
    ("init.svc.surfaceflinger", "running"),
]

PROC_CPUINFO = """\
Processor\t: ARMv7 Processor rev 5 (v7l)
BogoMIPS\t: 996.14
Features\t: swp half thumb fastmult vfp edsp neon vfpv3 
CPU implementer\t: 0x41
CPU architecture: 7
CPU part\t: 0xc08
CPU revision\t: 5

Hardware\t: Freescale MX53 ARD Board
Revision\t: 53200
Serial\t\t: 0000000000000000
"""

PROC_VERSION = "Linux version 2.6.35.3-02078-gb13b9f26680 (vmadmin@KRDMAPF04R) (gcc version 4.4.3 (GCC) ) #1 PREEMPT Tue Jun 27 09:12:17 KST 2023\n"
PROC_CMDLINE = "console=ttymxc0,115200 init=/init video=mxcfb0:dev=ldb,1280x720M@60,if=RGB24,bpp=32 fbmem=28M androidboot.hardware=imx53_ard\n"

PROC_MEMINFO = """\
MemTotal:         497664 kB
MemFree:          218432 kB
Buffers:           12288 kB
Cached:            98304 kB
SwapCached:            0 kB
Active:           142336 kB
Inactive:          89088 kB
Active(anon):     120832 kB
Inactive(anon):     3072 kB
Active(file):      21504 kB
Inactive(file):    86016 kB
Unevictable:           0 kB
Mlocked:               0 kB
SwapTotal:        262140 kB
SwapFree:         262140 kB
Dirty:                 0 kB
Writeback:             0 kB
AnonPages:        123904 kB
Mapped:            56320 kB
Shmem:               256 kB
Slab:              15360 kB
SReclaimable:       8192 kB
SUnreclaim:         7168 kB
KernelStack:        3072 kB
PageTables:         4096 kB
NFS_Unstable:          0 kB
Bounce:                0 kB
WritebackTmp:          0 kB
CommitLimit:      511040 kB
Committed_AS:     518144 kB
VmallocTotal:     385024 kB
VmallocUsed:       47104 kB
VmallocChunk:     323584 kB
"""

PROC_PARTITIONS = """\
major minor  #blocks  name
 179        0    7634944 mmcblk0
 179        1      16384 mmcblk0p1
 179        2     409600 mmcblk0p2
 179        3     262144 mmcblk0p3
 179        4          1 mmcblk0p4
 179        5     880640 mmcblk0p5
 179        6     262144 mmcblk0p6
"""

PS_OUTPUT = """\
USER     PID   PPID  VSIZE  RSS     WCHAN    PC         NAME
root      1     0     288    180   c009b7f8 00008b68 S /init
root      2     0     0      0     c0065098 00000000 S kthreadd
root      3     2     0      0     c0051e94 00000000 S ksoftirqd/0
root      4     2     0      0     c0061e80 00000000 S watchdog/0
system    50    1     768    312   c009b7f8 afe0cf44 S /system/bin/servicemanager
root      51    1     1440   580   c009b7f8 afe0cf44 S /system/bin/vold
root      52    1     3096   724   c009b7f8 afe0d60c S /system/bin/netd
root      53    1     688    324   c009b7f8 afe0cf44 S /system/bin/debuggerd
radio     54    1     4832   1284  c009b7f8 afe0cf44 S /system/bin/rild
system    55    1     18432  6144  ffffffff afe0c950 S /system/bin/surfaceflinger
root      56    1     32484  14820 c009b7f8 afe0cf44 S zygote
media     57    1     16428  4212  ffffffff afe0c950 S /system/bin/mediaserver
root      58    1     3328   620   ffffffff afe0c950 S /sbin/adbd
system    95    56    142588 32412 ffffffff afe0c950 S system_server
radio     142   56    82412  18920 ffffffff afe0c950 S com.android.phone
app_10    198   56    74312  16420 ffffffff afe0c950 S com.android.systemui
app_21    245   56    88412  19240 ffffffff afe0c950 S com.lge.telematics
app_22    278   56    65412  14820 ffffffff afe0c950 S com.windriver
app_25    312   56    71240  15620 ffffffff afe0c950 S com.hkmc.downloadservice
"""

MOUNTS_OUTPUT = """\
rootfs / rootfs ro,relatime 0 0
tmpfs /dev tmpfs rw,relatime,mode=755 0 0
devpts /dev/pts devpts rw,relatime,mode=600 0 0
proc /proc proc rw,relatime 0 0
sysfs /sys sysfs rw,relatime 0 0
none /acct cgroup rw,relatime,cpuacct 0 0
tmpfs /mnt/asec tmpfs rw,relatime,mode=755,gid=1000 0 0
tmpfs /mnt/obb tmpfs rw,relatime,mode=755,gid=1000 0 0
none /dev/cpuctl cgroup rw,relatime,cpu 0 0
/dev/block/mmcblk0p2 /system ext4 ro,relatime,barrier=1,data=ordered 0 0
/dev/block/mmcblk0p5 /data ext4 rw,nosuid,nodev,noatime,barrier=1,data=ordered,noauto_da_alloc 0 0
/dev/block/mmcblk0p6 /cache ext4 rw,nosuid,nodev,noatime,barrier=1,data=ordered 0 0
"""

DF_OUTPUT = """\
Filesystem             Size   Used   Free   Blksize
/dev                   243M    48K   243M   4096
/mnt/asec              243M     0K   243M   4096
/mnt/obb               243M     0K   243M   4096
/system                393M   214M   179M   4096
/data                  840M   112M   728M   4096
/cache                 243M     4M   239M   4096
"""

NETCFG_OUTPUT = """\
lo       UP    127.0.0.1       255.0.0.0       0x00000049
eth0     UP    172.16.0.101    255.255.0.0     0x00001043
"""

IFCONFIG_ETH0 = """\
eth0      Link encap:Ethernet  HWaddr %(mac)s
          inet addr:172.16.0.101  Bcast:172.16.255.255  Mask:255.255.0.0
          UP BROADCAST RUNNING MULTICAST  MTU:1500  Metric:1
          RX packets:14523 errors:0 dropped:0 overruns:0 frame:0
          TX packets:8921 errors:0 dropped:0 overruns:0 carrier:0
          collisions:0 txqueuelen:1000
          RX bytes:2156890 (2.0 MiB)  TX bytes:1245678 (1.1 MiB)
"""

IFCONFIG_LO = """\
lo        Link encap:Local Loopback
          inet addr:127.0.0.1  Mask:255.0.0.0
          UP LOOPBACK RUNNING  MTU:16436  Metric:1
          RX packets:1245 errors:0 dropped:0 overruns:0 frame:0
          TX packets:1245 errors:0 dropped:0 overruns:0 carrier:0
          collisions:0 txqueuelen:0
          RX bytes:102456 (100.0 KiB)  TX bytes:102456 (100.0 KiB)
"""

PACKAGES_OUTPUT = """\
package:/system/app/AccountAndSyncSettings.apk=com.android.providers.subscribedfeeds
package:/system/app/ApplicationsProvider.apk=com.android.providers.applications
package:/system/app/CalendarProvider.apk=com.android.providers.calendar
package:/system/app/CertInstaller_pr.apk=com.android.certinstaller
package:/system/app/ContactsProvider.apk=com.android.providers.contacts
package:/system/app/DebuggingTools.apk=com.android.debugtools
package:/system/app/DefaultContainerService.apk=com.android.defcontainer
package:/system/app/DownloadProvider.apk=com.android.providers.downloads
package:/system/app/DrmProvider.apk=com.android.providers.drm
package:/system/app/HKMC_AllMenu.apk=com.hkmc.system.app.allmenu
package:/system/app/HKMC_AppStore_pr.apk=com.hkmc.system.app.appstore
package:/system/app/HKMC_DownloadMenu_pr.apk=com.hkmc.system.app.downloadmenu
package:/system/app/HKMC_DownloadService.apk=com.hkmc.downloadservice
package:/system/app/HKMC_EngineerMode.apk=com.hkmc.system.app.engineermode
package:/system/app/HKMC_FileExplorer.apk=com.hkmc.fileexplorer
package:/system/app/HKMC_IBoxPremierSystemUI.apk=com.android.systemui
package:/system/app/HKMC_Modem_EngineerMode.apk=com.hkmc.modem.engineermode
package:/system/app/HKMC_Provision.apk=com.hkmc.provision
package:/system/app/HKMC_RingtoneDialog.apk=com.hkmc.ringtonedialog
package:/system/app/HKMC_SaveFrame.apk=com.hkmc.saveframe
package:/system/app/HKMC_SecurityManager.apk=com.hkmc.securitymanager
package:/system/app/HKMC_ServerVR.apk=com.hkmc.servervr
package:/system/app/HKMC_SwUpdate.apk=com.hkmc.system.app.swupdate
package:/system/app/HKMC_TAppSafetyAndGIS_pr.apk=com.hkmc.telematics.apps
package:/system/app/HKMC_TAppService.apk=com.hkmc.telematics.service
package:/system/app/HKMC_TAppVRM_pr.apk=com.hkmc.telematics.vrm
package:/system/app/HKMC_TelematicsProvider.apk=com.hkmc.telematics.provider
package:/system/app/HKMC_TelematicsWebView_pr.apk=com.hkmc.telematics.webview
package:/system/app/HKMC_VLS_pr.apk=com.hkmc.mediazen.vls
package:/system/app/HTMLViewer.apk=com.android.htmlviewer
package:/system/app/iBoxDevTools.apk=com.hkmc.iboxdevtools
package:/system/app/IBoxFallback.apk=com.hkmc.iboxfallback
package:/system/app/KoreanIME_pr.apk=com.hkmc.koreanime
package:/system/app/LatinIME_pr.apk=com.android.inputmethod.latin
package:/system/app/Launcher2_pr.apk=com.android.launcher
package:/system/app/LogStoreProvider.apk=com.hkmc.logstoreprovider
package:/system/app/MadmServices.apk=com.hkmc.madm
package:/system/app/MediaProvider.apk=com.android.providers.media
package:/system/app/MostClient.apk=com.hkmc.most.client
package:/system/app/NaviPopupService.apk=com.hkmc.navipopup
package:/system/app/PackageInstaller.apk=com.android.packageinstaller
package:/system/app/Phone_pr.apk=com.android.phone
package:/system/app/PicoTts.apk=com.svox.pico
package:/system/app/QuickSearchBox.apk=com.android.quicksearchbox
package:/system/app/Settings_pr.apk=com.android.settings
package:/system/app/SettingsProvider.apk=com.android.providers.settings
package:/system/app/StatusBarHelper.apk=com.hkmc.statusbarhelper
package:/system/app/TelephonyProvider.apk=com.android.providers.telephony
package:/system/app/TtsService.apk=com.svox.pico.ttsservice
package:/system/app/UserDictionaryProvider.apk=com.android.providers.userdictionary
package:/system/app/VpnServices.apk=com.android.vpnservices
"""

LOGCAT_SAMPLE = """\
--------- beginning of /dev/log/system
06-27 09:12:45.120 I/Vold    (   51): Vold 2.1 (the Android Storage Daemon) firing up
06-27 09:12:45.180 I/Netd    (   52): Netd 1.0 starting
--------- beginning of /dev/log/main
06-27 09:12:45.220 I/ServiceManager(   50): service manager initialized
06-27 09:12:45.310 I/SurfaceFlinger(   55): SurfaceFlinger is starting
06-27 09:12:45.320 I/SurfaceFlinger(   55): SurfaceFlinger's main thread ready to run. Initializing graphics H/W...
06-27 09:12:45.450 I/Zygote  (   56): Preloading classes...
06-27 09:12:46.020 I/adbd    (   58): adb_main: listening on tcp:31594
06-27 09:12:46.510 I/SystemServer(   95): Entered the Android system server!
06-27 09:12:47.100 I/ActivityManager(   95): System now ready
06-27 09:12:48.210 I/TelematicsService(  245): TelematicsService initialized on MOST node 172.16.0.101
"""

DMESG_OUTPUT = """\
[    0.000000] Linux version 2.6.35.3-02078-gb13b9f26680 (vmadmin@KRDMAPF04R) (gcc version 4.4.3 (GCC) ) #1 PREEMPT Tue Jun 27 09:12:17 KST 2023
[    0.000000] Kernel command line: console=ttymxc0,115200 init=/init video=mxcfb0:dev=ldb,1280x720M@60,if=RGB24,bpp=32 fbmem=28M androidboot.hardware=imx53_ard
[    0.000000] CPU: ARMv7 Processor [411fc085] revision 5 (ARMv7), cr=10c53c7f
[    0.000000] Machine: Freescale MX53 ARD Board
[    0.000000] Memory: 486MB = 486MB total
[    0.000000] Memory: 475136KB/497664KB available (4096K kernel code, 22528K reserved, 2048K data, 256K init)
[    0.264120] Freescale i.MX53 ARD Board initialized
[    0.280000] Console: colour dummy device 80x30
[    0.350000] Calibrating delay loop... 996.14 BogoMIPS (lpj=4980736)
[    0.420000] Mount-cache hash table entries: 512
[    0.580000] NET: Registered protocol family 16
[    0.780000] i.MX IOMUX: 266 pins registered
[    1.020000] Serial: IMX driver
[    1.030000] imx-uart.0: ttymxc0 at MMIO 0x53fbc000 (irq = 31) is a IMX
[    1.240000] fec: probe of fec.0 failed with error -16
[    1.580000] mxc_sdhci: MXC SDHCI Controller Driver.
[    1.590000] mxc_sdhci: mmc0: no card present
[    1.880000] mmc1: new high speed MMC card at address 0001
[    1.890000] mmcblk0: mmc1:0001 004GA0 7.28 GiB
[    1.900000] mmcblk0: p1 p2 p3 p4 < p5 p6 >
[    2.420000] MOST MediaLB driver v1.0 for OS81110
[    2.580000] mostnet0 (eth0): registered, MAC 00:11:20:00:00:01
[    2.760000] CSR UniFi WiFi driver loaded (sdio_emb, v5.0.0.3)
[    2.950000] i.MX5x VPU initialized. fw version: 3.1.1
[    3.100000] input: ibox_touch as /devices/virtual/input/input0
[    3.250000] USB OTG: host/gadget mode initialized
[    4.200000] EXT4-fs (mmcblk0p2): mounted filesystem with ordered data mode
[    4.300000] EXT4-fs (mmcblk0p5): mounted filesystem with ordered data mode
[    4.350000] EXT4-fs (mmcblk0p6): mounted filesystem with ordered data mode
"""

SYSTEM_BIN = (
    "alsa_amixer alsa_aplay alsa_ctl alsa_gloop alsa_poll am amossu "
    "app_process applypatch audioloop bmgr bootanimation bsdtar bugreport "
    "cand cdda_player chat check_prereq csrbtradiooptions csrbtrild "
    "dalvikvm dbus-daemon debuggerd dexopt dhcpcd dispd dnsmasq dumpstate "
    "dumpsys dvz e2fsck export_log factoryd fsck_msdos gdbjithelper "
    "gpsdate grab_cand grab_evdev gzip hiddev iboximg_ver ime input "
    "installd iptables k2lacsdaemon keystore keystore_cli linker logcat "
    "logwrapper mediaserver micom_mode micom_power micomclient micomd "
    "micomreset mke2fs monkey mtpd ndc netcfg netd openssl otg ping pm "
    "pppd racoon radiooptions record resize2fs restore_data resume_util "
    "rild sdcard secctl ser2net service servicemanager sh showlease "
    "stagefright stopmicomreset surfaceflinger svc system_server tc "
    "testid3 toolbox udisk_remount unifi_config unifi_coredump "
    "unifi_manager unifi_mib unififw updater vdc version_getterd vold "
    "wpa_cli wpa_supplicant"
)

SYSTEM_XBIN = (
    "add-property-tag btool bttest cpueater crasher daemonize dbus-monitor "
    "dbus-send dexdump directiotest latencytop librank nc netperf netserver "
    "opcontrol oprofiled procmem procrank rawbu scp showmap showslab "
    "sqlite3 ssh strace su tcpdump timeinfo vfp-crasher"
)

SYSTEM_APP = (
    "AccountAndSyncSettings.apk  HKMC_TAppVRM_pr.apk\n"
    "ApplicationsProvider.apk    HKMC_TelematicsProvider.apk\n"
    "CalendarProvider.apk        HKMC_TelematicsWebView_pr.apk\n"
    "CertInstaller_pr.apk        HKMC_VLS_pr.apk\n"
    "ContactsProvider.apk        HTMLViewer.apk\n"
    "DebuggingTools.apk          iBoxDevTools.apk\n"
    "DefaultContainerService.apk IBoxFallback.apk\n"
    "DH_45NA.expkg               KoreanIME_pr.apk\n"
    "DownloadProvider.apk        LatinIME_pr.apk\n"
    "DrmProvider.apk             Launcher2_pr.apk\n"
    "HKMC_AllMenu.apk            LogStoreProvider.apk\n"
    "HKMC_AppStore_pr.apk        MadmServices.apk\n"
    "HKMC_DownloadMenu_pr.apk    MediaProvider.apk\n"
    "HKMC_DownloadService.apk    MostClient.apk\n"
    "HKMC_EngineerMode.apk       NaviPopupService.apk\n"
    "HKMC_FileExplorer.apk       PackageInstaller.apk\n"
    "HKMC_IBoxPremierSystemUI.apk Phone_pr.apk\n"
    "HKMC_Modem_EngineerMode.apk PicoTts.apk\n"
    "HKMC_Provision.apk          QuickSearchBox.apk\n"
    "HKMC_RingtoneDialog.apk     Settings_pr.apk\n"
    "HKMC_SaveFrame.apk          SettingsProvider.apk\n"
    "HKMC_SecurityManager.apk    StatusBarHelper.apk\n"
    "HKMC_ServerVR.apk           TelephonyProvider.apk\n"
    "HKMC_SwUpdate.apk           TtsService.apk\n"
    "HKMC_TAppSafetyAndGIS_pr.apk UserDictionaryProvider.apk\n"
    "HKMC_TAppService.apk        VpnServices.apk\n"
)

SYSTEM_LIB_FIRST20 = (
    "libaah_rtp.so\n"
    "libEGL.so\n"
    "libFFTEm.so\n"
    "libGLESv1_CM.so\n"
    "libGLESv2.so\n"
    "libOpenMAXAL.so\n"
    "libOpenSLES.so\n"
    "libSR_AudioIn.so\n"
    "libWnnEngDic.so\n"
    "libWnnJpnDic.so\n"
    "libandroid.so\n"
    "libandroid_runtime.so\n"
    "libandroid_servers.so\n"
    "libaudioeffect_jni.so\n"
    "libaudioflinger.so\n"
    "libbinder.so\n"
    "libc.so\n"
    "libcamera_client.so\n"
    "libcameraservice.so\n"
    "libcorkscrew.so\n"
    "...\n"
    "(listing too large)\n"
)

STAGEFRIGHT_LIST = """\
 OMX.Freescale.std.video_decoder.avc.hw-based
 OMX.Freescale.std.video_decoder.mpeg4.hw-based
 OMX.Freescale.std.video_decoder.wmv.hw-based
 OMX.Freescale.std.video_decoder.h263.sw-based
 OMX.Freescale.std.video_encoder.avc.hw-based
 OMX.Freescale.std.audio_decoder.mp3.sw-based
 OMX.Freescale.std.audio_decoder.aac.sw-based
 OMX.Freescale.std.audio_decoder.wma.sw-based
 OMX.google.vorbis.decoder
 OMX.google.amrnb.decoder
 OMX.google.amrnb.encoder
 OMX.google.amrwb.decoder
"""

INIT_RC = """\
on early-init
    start ueventd

on init

sysclktz 0

loglevel 3

# setup the global environment
    export PATH /sbin:/vendor/bin:/system/sbin:/system/bin:/system/xbin
    export LD_LIBRARY_PATH /vendor/lib:/system/lib
    export ANDROID_BOOTLOGO 1
    export ANDROID_ROOT /system
    export ANDROID_ASSETS /system/app
    export ANDROID_DATA /data
    export EXTERNAL_STORAGE /mnt/sdcard
    export EXTERNAL_STORAGE_SD /mnt/sdcard
    export EXTERNAL_STORAGE_UDISK /mnt/udisk
    export EXTERNAL_STORAGE_EXTSD /mnt/extsd
    export ASEC_MOUNTPOINT /mnt/asec
    export LOOP_MOUNTPOINT /mnt/obb
    export SHM_MOUNTPOINT /mnt/shm
    export BOOTCLASSPATH /system/framework/core.jar:/system/framework/bouncycastle.jar:/system/framework/ext.jar:/system/framework/framework.jar:/system/framework/android.policy.jar:/system/framework/services.jar:/system/framework/core-junit.jar

    export LIGHTSENSOR_PATH /sys/class/i2c-adapter/i2c-1/1-0044
    export VPU_FW_PATH /system/lib/firmware/vpu
    export CODEC_SHM_PATH /mnt/shm
    export GST_PLUGIN_PATH /system/lib/gst_plugins
    export CORE_REGISTER_FILE /system/etc/core_register
    export COMPONENT_REGISTER_FILE /system/etc/component_register
    export CONTENTPIPE_REGISTER_FILE /system/etc/contentpipe_register

# Backward compatibility
    symlink /system/etc /etc
    symlink /sys/kernel/debug /d

# Right now vendor lives on the same filesystem as system,
# but someday that may change.
    symlink /system/vendor /vendor

# create mountpoints
    mkdir /mnt 0775 root system
    mkdir /mnt/sdcard 0000 system system
    mkdir /mnt/extsd 0000 system system
    mkdir /mnt/udisk 0000 system system

# Create cgroup mount point for cpu accounting
    mkdir /acct
    mount cgroup none /acct cpuacct
    mkdir /acct/uid
"""

WPA_CLI_STATUS = """\
wpa_state=DISCONNECTED
ip_address=0.0.0.0
address=00:00:00:00:00:00
"""

# Default MAC address for the iBox eth0 interface
DEFAULT_MAC = "00:11:20:00:00:01"

# Global MAC address (set at start-up via CLI)
_mac_address = DEFAULT_MAC

# Stuck update state simulation (docs/28)
_stuck_state = False
_stuck_files = {}


def init_stuck_state(stuck=True):
    """Initialize or clear the wedged update state on the dummy iBox."""
    global _stuck_state, _stuck_files
    _stuck_state = stuck
    if stuck:
        _stuck_files = {
            "/cache/recovery/update.cfg": b"--update_package=/update/update.zip\n",
            "/cache/recovery/command": b"--update_package=/update/update.zip\n",
            "/update/premier": b"",
            "/update/update.zip": b"PK\x03\x04(stuck_update)",
            "/update/update.ini": b"[PRODUCT_INFO]\nCONFIG_PRODUCT_MODEL_TYPE=10\n",
            "/update/update_encrypted.zip": b"PK\x03\x04(enc)",
            "/update/otacerts.zip": b"PK\x03\x04(cert)",
            "/update/checksum": b"hash\n",
            "/update/version.000": b"PR.DH.NA.E400.230627\n",
        }
        try:
            with open("/tmp/ibox_swdl.update_cfg", "w") as f:
                f.write("stuck\n")
        except Exception:
            pass
    else:
        _stuck_files.clear()
        try:
            if os.path.exists("/tmp/ibox_swdl.update_cfg"):
                os.unlink("/tmp/ibox_swdl.update_cfg")
        except Exception:
            pass



def _build_prop_dict():
    """Return BUILD_PROP_LINES as a dict for fast key lookup."""
    return dict(BUILD_PROP_LINES)


def _uptime_string():
    """Generate an uptime string reflecting emulated seconds since boot."""
    secs = int(time.time()) % 86400
    days = secs // 86400
    hours = (secs % 86400) // 3600
    mins = (secs % 3600) // 60
    if days > 0:
        return "up %d days, %d:%02d, load average: 0.12, 0.08, 0.05\n" % (days, hours, mins)
    return "up 0 days, %d:%02d, load average: 0.12, 0.08, 0.05\n" % (hours, mins)


def _date_string():
    """Current time formatted like Android 2.3 ``date`` output."""
    t = time.localtime()
    days = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"]
    months = ["Jan", "Feb", "Mar", "Apr", "May", "Jun",
              "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"]
    return "%s %s %2d %02d:%02d:%02d KST %d\n" % (
        days[t.tm_wday], months[t.tm_mon - 1], t.tm_mday,
        t.tm_hour, t.tm_min, t.tm_sec, t.tm_year)


def _free_output():
    """Output that mimics busybox ``free`` on a 486 MB device."""
    return (
        "             total       used       free     shared    buffers     cached\n"
        "Mem:        497664     279232     218432        256      12288      98304\n"
        "-/+ buffers/cache:     168640     329024\n"
        "Swap:       262140          0     262140\n"
    )


def _ifconfig_output(iface=None):
    """Return ifconfig output, optionally filtered to a single interface."""
    eth0 = IFCONFIG_ETH0 % {"mac": _mac_address}
    if iface == "eth0":
        return eth0
    if iface == "lo":
        return IFCONFIG_LO
    if iface is not None:
        return "error: device '%s' not found\n" % iface
    return eth0 + "\n" + IFCONFIG_LO


def _ip_addr_output():
    """Output that mimics ``ip addr`` or ``ip a``."""
    return (
        "1: lo: <LOOPBACK,UP,LOWER_UP> mtu 16436 qdisc noqueue state UNKNOWN\n"
        "    link/loopback 00:00:00:00:00:00 brd 00:00:00:00:00:00\n"
        "    inet 127.0.0.1/8 scope host lo\n"
        "2: eth0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc pfifo_fast state UP qlen 1000\n"
        "    link/ether %s brd ff:ff:ff:ff:ff:ff\n"
        "    inet 172.16.0.101/16 brd 172.16.255.255 scope global eth0\n"
    ) % _mac_address.lower()


def _ip_route_output():
    return (
        "default via 172.16.0.1 dev eth0\n"
        "172.16.0.0/16 dev eth0 proto kernel scope link src 172.16.0.101\n"
    )


def _dumpsys_activity():
    return (
        "ACTIVITY MANAGER ACTIVITIES (dumpsys activity)\n"
        "  Main stack:\n"
        "  * TaskRecord{41294bd0 #2 A com.lge.telematics}\n"
        "    * Hist #0: ActivityRecord{41285a78 com.lge.telematics/.MainActivity}\n"
        "      mResumed=true mStopped=false\n"
    )


def _dumpsys_meminfo():
    return (
        "Applications Memory Usage (kB):\n"
        "Uptime: 345600 Realtime: 345600\n"
        "\n"
        "Total PSS by process:\n"
        "    32412 kB: system (pid 95)\n"
        "    19240 kB: com.lge.telematics (pid 245)\n"
        "    18920 kB: com.android.phone (pid 142)\n"
        "    16420 kB: com.android.systemui (pid 198)\n"
        "\n"
        "Total RAM: 497664 kB\n"
        " Free RAM: 218432 kB\n"
        " Used RAM: 279232 kB\n"
    )


def _dumpsys_package():
    return (
        "Packages:\n"
        "  Package [com.lge.telematics] (41284e30):\n"
        "    versionCode=1 targetSdk=10\n"
        "    versionName=1.0\n"
        "    flags=[ SYSTEM HAS_CODE ALLOW_CLEAR_USER_DATA ]\n"
        "  Package [com.android.systemui] (41283a10):\n"
        "    versionCode=10 targetSdk=10\n"
        "    versionName=2.3.4\n"
        "    flags=[ SYSTEM PERSISTENT HAS_CODE ALLOW_CLEAR_USER_DATA ]\n"
    )


def _ls_root():
    return "cache\nconfig\nd\ndata\ndev\netc\ninit\ninit.rc\nproc\nsbin\nsdcard\nsys\nsystem\nvendor\n"


def _ls_data():
    return "anr\napp\ndalvik-cache\ndata\nlocal\nmisc\nsystem\n"


def _handle_grep(full_output, grep_args):
    """Apply a simple grep filter on output lines."""
    # grep_args is the part after 'grep', e.g. "-i pattern" or just "pattern"
    parts = grep_args.strip().split()
    if not parts:
        return full_output
    ignore_case = False
    invert = False
    pattern = None
    idx = 0
    while idx < len(parts):
        if parts[idx] == "-i":
            ignore_case = True
            idx += 1
        elif parts[idx] == "-v":
            invert = True
            idx += 1
        elif parts[idx].startswith("-") and len(parts[idx]) > 1:
            # Skip other flags
            idx += 1
        else:
            pattern = parts[idx]
            break
    if pattern is None:
        return full_output
    lines = full_output.split("\n")
    result = []
    for line in lines:
        hay = line.lower() if ignore_case else line
        pat = pattern.lower() if ignore_case else pattern
        match = pat in hay
        if match != invert:
            result.append(line)
    return "\n".join(result)
    # Note: trailing newline handled by caller


def handle_shell_cmd(cmd_text):
    """Parse and execute an emulated iBox shell command.

    Returns the response as bytes.
    """
    raw = cmd_text.strip()
    if not raw:
        return b""

    # Handle semicolons — execute sequentially and concatenate output
    if ";" in raw:
        parts = raw.split(";")
        out = b""
        for part in parts:
            out += handle_shell_cmd(part)
        return out

    # Handle pipes — execute first command, optionally grep the rest
    if "|" in raw:
        segments = raw.split("|")
        first = segments[0].strip()
        first_out = handle_shell_cmd(first)
        for seg in segments[1:]:
            seg = seg.strip()
            if seg.startswith("grep"):
                grep_args = seg[4:].strip()
                filtered = _handle_grep(first_out.decode("utf-8", "replace"), grep_args)
                if filtered and not filtered.endswith("\n"):
                    filtered += "\n"
                first_out = filtered.encode("utf-8")
            # Other piped commands are silently ignored
        return first_out

    c = raw

    # --- Exact / prefix matches ---

    if c == "id":
        return b"uid=0(root) gid=0(root)\n"

    if c == "whoami":
        return b"root\n"

    if c == "hostname":
        return b"localhost\n"

    if c == "pwd":
        return b"/\n"

    if c == "date":
        return _date_string().encode("utf-8")

    if c == "uptime":
        return _uptime_string().encode("utf-8")

    if c == "free":
        return _free_output().encode("utf-8")

    if c == "sync":
        return b""

    if c == "exit":
        return b""

    if c.startswith("cd "):
        return b""

    if c == "reboot" or c.startswith("reboot "):
        return b""

    # --- rm (Phase 2 unwedge support) ---
    if c.startswith("rm ") or c == "rm":
        parts = c.split()
        args = [p for p in parts[1:] if not p.startswith("-")]
        for p in args:
            if p in _stuck_files:
                del _stuck_files[p]
            if p == "/cache/recovery/update.cfg":
                try:
                    if os.path.exists("/tmp/ibox_swdl.update_cfg"):
                        os.unlink("/tmp/ibox_swdl.update_cfg")
                except Exception:
                    pass
            if p.startswith("/update"):
                to_del = [k for k in _stuck_files if k.startswith("/update")]
                for k in to_del:
                    del _stuck_files[k]
        return b""

    # --- echo ---
    if c.startswith("echo "):
        text = c[5:]
        # Strip surrounding quotes if present
        if len(text) >= 2 and text[0] == text[-1] and text[0] in ('"', "'"):
            text = text[1:-1]
        return (text + "\n").encode("utf-8")
    if c == "echo":
        return b"\n"

    # --- uname ---
    if c == "uname -a":
        return b"Linux localhost 2.6.35.3-02078-gb13b9f26680 #1 PREEMPT Tue Jun 27 09:12:17 KST 2023 armv7l GNU/Linux\n"
    if c == "uname -r":
        return b"2.6.35.3-02078-gb13b9f26680\n"
    if c == "uname -m":
        return b"armv7l\n"
    if c.startswith("uname"):
        return b"Linux\n"

    # --- getprop ---
    if c == "getprop":
        out = []
        for k, v in BUILD_PROP_LINES:
            out.append("[%s]: [%s]\n" % (k, v))
        return "".join(out).encode("utf-8")
    if c.startswith("getprop "):
        key = c[8:].strip()
        props = _build_prop_dict()
        val = props.get(key, "")
        if val:
            return ("[%s]: [%s]\n" % (key, val)).encode("utf-8")
        return b"\n"

    # --- cat ---
    if c.startswith("cat "):
        path = c[4:].strip()
        if path == "/proc/version":
            return PROC_VERSION.encode("utf-8")
        if path == "/proc/cpuinfo":
            return PROC_CPUINFO.encode("utf-8")
        if path == "/proc/meminfo":
            return PROC_MEMINFO.encode("utf-8")
        if path == "/proc/cmdline":
            return PROC_CMDLINE.encode("utf-8")
        if path == "/proc/partitions":
            return PROC_PARTITIONS.encode("utf-8")
        if path == "/proc/mounts":
            return MOUNTS_OUTPUT.encode("utf-8")
        if path in ("/system/build.prop", "/default.prop", "/data/local.prop"):
            out = ["# Android 2.3.4 iBox build.prop\n"]
            for k, v in BUILD_PROP_LINES:
                out.append("%s=%s\n" % (k, v))
            return "".join(out).encode("utf-8")
        if path == "/sys/class/net/eth0/address":
            return (_mac_address + "\n").encode("utf-8")
        if path == "/init.rc":
            return INIT_RC.encode("utf-8")
        if path in _stuck_files:
            return _stuck_files[path]
        if path == "/cache/recovery/update.cfg":
            return b"cat: /cache/recovery/update.cfg: No such file or directory\n"
        if path == "/cache/recovery/command":
            return b"cat: /cache/recovery/command: No such file or directory\n"
        return ("cat: %s: No such file or directory\n" % path).encode("utf-8")

    # --- ps ---
    if c in ("ps", "ps aux", "ps -ef", "ps -A"):
        return PS_OUTPUT.encode("utf-8")
    if c.startswith("ps"):
        return PS_OUTPUT.encode("utf-8")

    # --- network commands ---
    if c == "netcfg":
        return NETCFG_OUTPUT.encode("utf-8")

    if c.startswith("ifconfig"):
        parts = c.split()
        if len(parts) >= 2:
            return _ifconfig_output(parts[1]).encode("utf-8")
        return _ifconfig_output().encode("utf-8")

    if c in ("ip addr", "ip a", "ip addr show", "ip a s"):
        return _ip_addr_output().encode("utf-8")
    if c in ("ip route", "ip route show", "ip r"):
        return _ip_route_output().encode("utf-8")
    if c.startswith("ip "):
        return _ip_addr_output().encode("utf-8")

    # --- mount / df ---
    if c == "mount":
        return MOUNTS_OUTPUT.encode("utf-8")
    if c == "df":
        return DF_OUTPUT.encode("utf-8")

    # --- pm ---
    if c == "pm list packages" or c == "pm list packages -f":
        return PACKAGES_OUTPUT.encode("utf-8")
    if c.startswith("pm list packages"):
        return PACKAGES_OUTPUT.encode("utf-8")
    if c.startswith("pm "):
        return b""

    # --- dumpsys ---
    if c.startswith("dumpsys activity"):
        return _dumpsys_activity().encode("utf-8")
    if c.startswith("dumpsys meminfo"):
        return _dumpsys_meminfo().encode("utf-8")
    if c.startswith("dumpsys package"):
        return _dumpsys_package().encode("utf-8")
    if c.startswith("dumpsys"):
        return _dumpsys_activity().encode("utf-8")

    # --- logcat ---
    if c.startswith("logcat"):
        return LOGCAT_SAMPLE.encode("utf-8")

    # --- dmesg ---
    if c == "dmesg" or c.startswith("dmesg "):
        return DMESG_OUTPUT.encode("utf-8")

    # --- ls ---
    if c.startswith("ls"):
        parts = c.split()
        # Strip flags
        args = [p for p in parts[1:] if not p.startswith("-")]
        path = args[0] if args else "/"
        # Normalize trailing slash
        if path.endswith("/") and len(path) > 1:
            path = path[:-1]
        if path == "/":
            return _ls_root().encode("utf-8")
        if path == "/system/bin":
            entries = SYSTEM_BIN.split()
            return ("\n".join(sorted(entries)) + "\n").encode("utf-8")
        if path == "/system/xbin":
            entries = SYSTEM_XBIN.split()
            return ("\n".join(sorted(entries)) + "\n").encode("utf-8")
        if path == "/system/app":
            return SYSTEM_APP.encode("utf-8")
        if path == "/system/lib":
            return SYSTEM_LIB_FIRST20.encode("utf-8")
        if path == "/data":
            return _ls_data().encode("utf-8")
        if path == "/system":
            return "app\nbin\nbuild.prop\netc\nframework\nlib\nmedia\nusr\nxbin\n".encode("utf-8")
        if path.startswith("/cache"):
            if path in ("/cache/recovery", "/cache/recovery/"):
                items = [k[len("/cache/recovery/"):] for k in _stuck_files if k.startswith("/cache/recovery/")]
                return ("\n".join(sorted(items)) + ("\n" if items else "")).encode("utf-8")
            items = [k[len("/cache/"):] for k in _stuck_files if k.startswith("/cache/")]
            return ("\n".join(sorted(items)) + ("\n" if items else "")).encode("utf-8")
        if path.startswith("/update"):
            items = [k[len("/update/"):] for k in _stuck_files if k.startswith("/update/")]
            return ("\n".join(sorted(items)) + ("\n" if items else "")).encode("utf-8")
        return ("ls: %s: No such file or directory\n" % path).encode("utf-8")

    # --- am ---
    if c.startswith("am start"):
        rest = c[8:].strip()
        return ("Starting: Intent { %s }\n" % rest).encode("utf-8")
    if c.startswith("am broadcast"):
        rest = c[12:].strip()
        return ("Broadcasting: Intent { %s }\nBroadcast completed: result=0\n" % rest).encode("utf-8")
    if c.startswith("am "):
        return b""

    # --- input ---
    if c.startswith("input tap ") or c.startswith("input keyevent "):
        return b""
    if c.startswith("input "):
        return b""

    # --- wpa_cli ---
    if c == "wpa_cli status" or c.startswith("wpa_cli "):
        return WPA_CLI_STATUS.encode("utf-8")

    # --- stagefright ---
    if c == "stagefright -l" or c.startswith("stagefright "):
        return STAGEFRIGHT_LIST.encode("utf-8")

    # --- Fallback: command not found ---
    # Extract the base command name for the error message
    base_cmd = c.split()[0] if c.split() else c
    return ("/system/bin/sh: %s: not found\n" % base_cmd).encode("utf-8")


def adb_crc(data):
    total = 0
    for b in data:
        total += b if isinstance(b, int) else ord(b)
    return total & 0xFFFFFFFF


def adb_send(sock, cmd, arg0, arg1, data=b""):
    hdr = struct.pack("<6I", cmd, arg0, arg1, len(data), adb_crc(data), cmd ^ 0xFFFFFFFF)
    sock.sendall(hdr + data)


def adb_recv(sock):
    raw = b""
    while len(raw) < 24:
        chunk = sock.recv(24 - len(raw))
        if not chunk:
            raise EOFError("socket closed reading header")
        raw += chunk
    cmd, arg0, arg1, data_len, data_crc, magic = struct.unpack("<6I", raw)
    if magic != (cmd ^ 0xFFFFFFFF):
        raise ValueError("magic mismatch: 0x%08x vs 0x%08x" % (magic, cmd ^ 0xFFFFFFFF))
    data = b""
    while len(data) < data_len:
        chunk = sock.recv(data_len - len(data))
        if not chunk:
            raise EOFError("socket closed reading data")
        data += chunk
    if adb_crc(data) != data_crc:
        raise ValueError("crc mismatch")
    return cmd, arg0, arg1, data


def serve_client(sock, state):
    """Handle a single ADB client connection with proper multi-channel support."""
    try:
        if state == "closed":
            sock.close()
            return
        elif state == "silent":
            time.sleep(300)
            return

        # Handshake: wait for A_CNXN
        cmd, a0, a1, data = adb_recv(sock)
        if cmd != A_CNXN:
            sock.close()
            return

        # Authentic iBox device banner
        banner = (
            b"device::ro.product.name=pr_dh_na;ro.product.model=pr_dh_na;"
            b"ro.product.device=imx53_ard;ro.build.version.release=2.3.4;"
            b"ro.build.display.id=pr_dh_na-eng 2.3.4 E400 eng.vmadmin.20230627.091217 test-keys\x00"
        )
        adb_send(sock, A_CNXN, A_VERSION, A_MAXDATA, banner)

        # Channel tracking: remote_id -> local_id
        next_remote_id = 1
        channels = {}  # remote_id -> local_id

        # Handle requests
        while True:
            cmd, a0, a1, data = adb_recv(sock)

            if cmd == A_OPEN:
                local_id = a0
                remote_id = next_remote_id
                next_remote_id += 1
                channels[remote_id] = local_id

                dest = data.rstrip(b"\x00")
                adb_send(sock, A_OKAY, remote_id, local_id)

                if dest.startswith(b"shell:"):
                    cmd_str = dest[6:].decode("utf-8", "ignore")
                    resp = handle_shell_cmd(cmd_str)
                    adb_send(sock, A_WRTE, remote_id, local_id, resp)
                    # Wait for OKAY from client
                    adb_recv(sock)
                    adb_send(sock, A_CLSE, remote_id, local_id)
                    if remote_id in channels:
                        del channels[remote_id]
                elif dest.startswith(b"sync:") or dest.startswith(b"reboot:"):
                    # Service stubs: acknowledge then close
                    adb_send(sock, A_CLSE, remote_id, local_id)
                    if remote_id in channels:
                        del channels[remote_id]
                else:
                    adb_send(sock, A_WRTE, remote_id, local_id, b"unknown service\n")
                    adb_recv(sock)
                    adb_send(sock, A_CLSE, remote_id, local_id)
                    if remote_id in channels:
                        del channels[remote_id]

            elif cmd == A_CLSE:
                # a0 = remote local_id, a1 = our remote_id
                rid = a1
                if rid in channels:
                    lid = channels[rid]
                    adb_send(sock, A_CLSE, rid, lid)
                    del channels[rid]
                # If no channels remain and the client closed the last one,
                # keep listening for more opens.

            elif cmd == A_OKAY:
                # Acknowledgement from client — no action needed
                pass

            elif cmd == A_WRTE:
                # Data from client on an existing channel — ack it
                rid = a1
                if rid in channels:
                    adb_send(sock, A_OKAY, rid, channels[rid])

    except Exception:
        pass
    finally:
        try:
            sock.close()
        except Exception:
            pass


class IBoxDummyServer(object):
    def __init__(self, host="172.16.0.101", ports=(31594, 5555), state="adb-open",
                 mac=DEFAULT_MAC):
        self.host = host
        self.ports = ports
        self.state = state
        self.mac = mac
        self.running = False
        self.threads = []
        self.sockets = []

    def start(self):
        global _mac_address
        _mac_address = self.mac
        self.running = True
        if self.state in ("stuck", "wedged"):
            init_stuck_state(True)
        else:
            init_stuck_state(False)
        if self.state == "closed":
            # In closed state, the host IP responds to ARP/ICMP, but no service
            # listens on the ports, resulting in TCP RST (ECONNREFUSED).
            return
        for p in self.ports:
            try:
                s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                s.bind((self.host, p))
                s.listen(5)
                self.sockets.append(s)
                t = threading.Thread(target=self._listen_loop, args=(s, p))
                t.daemon = True
                t.start()
                self.threads.append(t)
            except Exception as e:
                sys.stderr.write("Failed to bind %s:%d: %s\n" % (self.host, p, e))

    def _listen_loop(self, sock, port):
        while self.running:
            try:
                c, _ = sock.accept()
                t = threading.Thread(target=serve_client, args=(c, self.state))
                t.daemon = True
                t.start()
            except Exception:
                break

    def stop(self):
        self.running = False
        init_stuck_state(False)
        for s in self.sockets:
            try:
                s.close()
            except Exception:
                pass


def selftest():
    sys.stdout.write("Running ibox_dummy self-test...\n")
    counts = [0, 0]  # [passed, failed] for Python 2.6 compatibility (no nonlocal)

    def _assert(cond, msg):
        if cond:
            counts[0] += 1
            sys.stdout.write("  PASS: %s\n" % msg)
        else:
            counts[1] += 1
            sys.stdout.write("  FAIL: %s\n" % msg)

    # ---- Test 1: closed mode ----
    sys.stdout.write("\n[1] Testing closed mode...\n")
    s_temp = socket.socket()
    s_temp.bind(("127.0.0.1", 0))
    port_closed = s_temp.getsockname()[1]
    s_temp.close()
    srv_closed = IBoxDummyServer(host="127.0.0.1", ports=(port_closed,), state="closed")
    srv_closed.start()
    try:
        c = socket.create_connection(("127.0.0.1", port_closed), timeout=1)
        _assert(False, "closed mode accepted connection unexpectedly")
        c.close()
    except (socket.error, EOFError):
        _assert(True, "closed mode — connection refused (TCP RST)")
    srv_closed.stop()

    # ---- Test 2: ADB handshake ----
    sys.stdout.write("\n[2] Testing ADB handshake...\n")
    server = IBoxDummyServer(host="127.0.0.1", ports=(0,), state="adb-open")
    server.start()
    actual_port = server.sockets[0].getsockname()[1]

    c = socket.create_connection(("127.0.0.1", actual_port), timeout=3)
    adb_send(c, A_CNXN, A_VERSION, A_MAXDATA, b"host::\x00")
    cmd, a0, a1, data = adb_recv(c)
    _assert(cmd == A_CNXN, "handshake A_CNXN received")
    _assert(b"2.3.4" in data, "banner contains Android 2.3.4")
    _assert(b"imx53_ard" in data, "banner contains imx53_ard")

    # ---- Test 3: shell:id ----
    sys.stdout.write("\n[3] Testing shell:id...\n")
    adb_send(c, A_OPEN, 1, 0, b"shell:id\x00")
    cmd, a0, a1, data = adb_recv(c)
    _assert(cmd == A_OKAY, "shell:id A_OKAY")
    cmd, rid, lid, data = adb_recv(c)
    _assert(cmd == A_WRTE, "shell:id A_WRTE")
    _assert(b"uid=0(root)" in data, "shell:id returns uid=0(root)")
    adb_send(c, A_OKAY, rid, lid)
    cmd, _, _, _ = adb_recv(c)
    _assert(cmd == A_CLSE, "shell:id A_CLSE")

    # ---- Test 4: shell:getprop ro.build.version.release ----
    sys.stdout.write("\n[4] Testing shell:getprop ro.build.version.release...\n")
    adb_send(c, A_OPEN, 2, 0, b"shell:getprop ro.build.version.release\x00")
    cmd, a0, a1, data = adb_recv(c)
    _assert(cmd == A_OKAY, "getprop single key A_OKAY")
    cmd, rid, lid, data = adb_recv(c)
    _assert(cmd == A_WRTE, "getprop single key A_WRTE")
    _assert(b"2.3.4" in data, "getprop returns 2.3.4")
    adb_send(c, A_OKAY, rid, lid)
    cmd, _, _, _ = adb_recv(c)
    _assert(cmd == A_CLSE, "getprop single key A_CLSE")

    # ---- Test 5: shell:getprop (full) ----
    sys.stdout.write("\n[5] Testing shell:getprop (full)...\n")
    adb_send(c, A_OPEN, 3, 0, b"shell:getprop\x00")
    cmd, a0, a1, data = adb_recv(c)
    _assert(cmd == A_OKAY, "getprop full A_OKAY")
    cmd, rid, lid, data = adb_recv(c)
    _assert(cmd == A_WRTE, "getprop full A_WRTE")
    _assert(b"[ro.build.version.release]: [2.3.4]" in data, "getprop full has 2.3.4")
    _assert(b"[service.adb.tcp.port]: [31594]" in data, "getprop full has 31594")
    adb_send(c, A_OKAY, rid, lid)
    cmd, _, _, _ = adb_recv(c)
    _assert(cmd == A_CLSE, "getprop full A_CLSE")

    # ---- Test 6: shell:ls /system/bin/ ----
    sys.stdout.write("\n[6] Testing shell:ls /system/bin/...\n")
    adb_send(c, A_OPEN, 4, 0, b"shell:ls /system/bin/\x00")
    cmd, a0, a1, data = adb_recv(c)
    _assert(cmd == A_OKAY, "ls /system/bin/ A_OKAY")
    cmd, rid, lid, data = adb_recv(c)
    _assert(cmd == A_WRTE, "ls /system/bin/ A_WRTE")
    _assert(b"sh\n" in data, "ls /system/bin/ contains sh")
    adb_send(c, A_OKAY, rid, lid)
    cmd, _, _, _ = adb_recv(c)
    _assert(cmd == A_CLSE, "ls /system/bin/ A_CLSE")

    # ---- Test 7: shell:uname -a ----
    sys.stdout.write("\n[7] Testing shell:uname -a...\n")
    adb_send(c, A_OPEN, 5, 0, b"shell:uname -a\x00")
    cmd, a0, a1, data = adb_recv(c)
    _assert(cmd == A_OKAY, "uname -a A_OKAY")
    cmd, rid, lid, data = adb_recv(c)
    _assert(cmd == A_WRTE, "uname -a A_WRTE")
    _assert(b"armv7l" in data, "uname -a contains armv7l")
    adb_send(c, A_OKAY, rid, lid)
    cmd, _, _, _ = adb_recv(c)
    _assert(cmd == A_CLSE, "uname -a A_CLSE")

    c.close()

    # ---- Test 8: Multiple concurrent channels ----
    sys.stdout.write("\n[8] Testing multiple concurrent channels...\n")
    c2 = socket.create_connection(("127.0.0.1", actual_port), timeout=3)
    adb_send(c2, A_CNXN, A_VERSION, A_MAXDATA, b"host::\x00")
    cmd, _, _, _ = adb_recv(c2)
    _assert(cmd == A_CNXN, "concurrent handshake")

    # Open channel A (shell:id)
    adb_send(c2, A_OPEN, 10, 0, b"shell:id\x00")
    cmd, rid_a, lid_a, _ = adb_recv(c2)
    _assert(cmd == A_OKAY, "concurrent ch-A A_OKAY")
    cmd, rid_a2, lid_a2, data_a = adb_recv(c2)
    _assert(cmd == A_WRTE, "concurrent ch-A A_WRTE")
    _assert(b"uid=0(root)" in data_a, "concurrent ch-A has uid=0(root)")
    adb_send(c2, A_OKAY, rid_a2, lid_a2)
    cmd, _, _, _ = adb_recv(c2)
    _assert(cmd == A_CLSE, "concurrent ch-A A_CLSE")

    # Open channel B (shell:whoami)
    adb_send(c2, A_OPEN, 11, 0, b"shell:whoami\x00")
    cmd, rid_b, lid_b, _ = adb_recv(c2)
    _assert(cmd == A_OKAY, "concurrent ch-B A_OKAY")
    cmd, rid_b2, lid_b2, data_b = adb_recv(c2)
    _assert(cmd == A_WRTE, "concurrent ch-B A_WRTE")
    _assert(b"root" in data_b, "concurrent ch-B has root")
    adb_send(c2, A_OKAY, rid_b2, lid_b2)
    cmd, _, _, _ = adb_recv(c2)
    _assert(cmd == A_CLSE, "concurrent ch-B A_CLSE")

    # Verify that the two channels got different remote_ids
    _assert(rid_a != rid_b, "concurrent channels have different remote_ids")

    c2.close()
    server.stop()

    # ---- Test 9: Stuck state and unwedge command sequence (docs/28) ----
    sys.stdout.write("\n[9] Testing stuck state and unwedge sequence...\n")
    server_stuck = IBoxDummyServer(host="127.0.0.1", ports=(0,), state="stuck")
    server_stuck.start()
    stuck_port = server_stuck.sockets[0].getsockname()[1]
    _assert(os.path.exists("/tmp/ibox_swdl.update_cfg"), "stuck state creates /tmp/ibox_swdl.update_cfg knob")

    cs = socket.create_connection(("127.0.0.1", stuck_port), timeout=3)
    adb_send(cs, A_CNXN, A_VERSION, A_MAXDATA, b"host::\x00")
    cmd, _, _, _ = adb_recv(cs)

    # 9a. Verify /cache/recovery/update.cfg exists
    adb_send(cs, A_OPEN, 20, 0, b"shell:cat /cache/recovery/update.cfg\x00")
    adb_recv(cs)  # A_OKAY
    _, rid, lid, data = adb_recv(cs)
    _assert(b"--update_package" in data, "stuck update.cfg is present")
    adb_send(cs, A_OKAY, rid, lid)
    adb_recv(cs)  # A_CLSE

    # 9b. Verify /update/ files exist
    adb_send(cs, A_OPEN, 21, 0, b"shell:ls /update\x00")
    adb_recv(cs)  # A_OKAY
    _, rid, lid, data = adb_recv(cs)
    _assert(b"premier" in data and b"update.zip" in data, "stuck /update contains files")
    adb_send(cs, A_OKAY, rid, lid)
    adb_recv(cs)  # A_CLSE

    # 9c. Run unwedge commands
    adb_send(cs, A_OPEN, 22, 0, b"shell:rm -f /cache/recovery/update.cfg /cache/recovery/command\x00")
    adb_recv(cs)  # A_OKAY
    _, rid, lid, _ = adb_recv(cs)
    adb_send(cs, A_OKAY, rid, lid)
    adb_recv(cs)  # A_CLSE

    adb_send(cs, A_OPEN, 23, 0, b"shell:rm -rf /update/*\x00")
    adb_recv(cs)  # A_OKAY
    _, rid, lid, _ = adb_recv(cs)
    adb_send(cs, A_OKAY, rid, lid)
    adb_recv(cs)  # A_CLSE

    # 9d. Assert files and knob are removed
    _assert(not os.path.exists("/tmp/ibox_swdl.update_cfg"), "/tmp/ibox_swdl.update_cfg knob removed on unwedge")

    adb_send(cs, A_OPEN, 24, 0, b"shell:cat /cache/recovery/update.cfg\x00")
    adb_recv(cs)  # A_OKAY
    _, rid, lid, data = adb_recv(cs)
    _assert(b"No such file" in data, "update.cfg confirmed gone after rm")
    adb_send(cs, A_OKAY, rid, lid)
    adb_recv(cs)  # A_CLSE

    cs.close()
    server_stuck.stop()

    # ---- Summary ----
    passed, failed = counts[0], counts[1]
    sys.stdout.write("\n--- Self-test summary: %d passed, %d failed ---\n" % (passed, failed))
    if failed > 0:
        sys.stdout.write("SELFTEST FAIL\n")
        return 1
    sys.stdout.write("SELFTEST PASS\n")
    return 0


def main():
    import optparse
    parser = optparse.OptionParser(description="Android 2.3.4 iBox Simulation")
    parser.add_option("--host", default=os.environ.get("IBOX_HOST", "172.16.0.101"), help="Host/IP to bind")
    parser.add_option("--ports", default="31594,5555", help="Comma-separated TCP ports")
    parser.add_option("--state", default="adb-open", help="adb-open, closed, or silent")
    parser.add_option("--mac", default=DEFAULT_MAC, help="MAC address for eth0 (default %s)" % DEFAULT_MAC)
    parser.add_option("--selftest", action="store_true", default=False, help="Run self test")
    options, args = parser.parse_args()

    if options.selftest:
        sys.exit(selftest())

    ports = [int(p.strip()) for p in options.ports.split(",") if p.strip()]
    server = IBoxDummyServer(host=options.host, ports=ports, state=options.state,
                             mac=options.mac)
    server.start()
    sys.stdout.write("ibox_dummy running on %s:%s (state=%s)\n" % (options.host, ports, options.state))
    sys.stdout.flush()

    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        server.stop()


if __name__ == "__main__":
    main()
