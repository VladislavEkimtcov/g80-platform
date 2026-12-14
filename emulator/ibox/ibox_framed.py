#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ibox_framed.py — Authentic iBox Framebuffer Daemon & App Grid Engine.

Renders and streams the authentic Genesis G80 iBox ECU display (Android 2.3.4,
HKMC_DownloadMenu_pr 3x3 App List grid, Mode 193) into the DIS head unit display sink.

Supports:
1. Shared feed disk (RUN/iboxfb.img) read by the DIS guest's libv4l2_ibox.so
   using the G80IBOXF block protocol.
2. Direct TCP streaming on port 5299 (libv4l2_ibox.so network listener).
3. Interactive touch handling (UDP port 5277 / carpanel.py) for selecting apps,
   navigating menus, and clicking Back/Settings buttons.
4. Mode screen rendering:
   - Mode 193: Authentic 3x3 App List grid (HKMC_DownloadMenu_pr)
   - Mode 212: Wi-Fi Settings (Settings_pr)
   - Mode 199: Vehicle Diagnostics (HKMC_TAppVRM_pr)
   - Mode 223: Engineering Mode (HKMC_EngineerMode)
   - Mode 214: Application Settings (Settings_pr)
   - Mode 207: Download Center (HKMC_AppStore_pr)
"""

import argparse
import errno
import json
import logging
import os
import signal
import socket
import struct
import sys
import threading
import time
from typing import Optional, Tuple

from PIL import Image, ImageDraw, ImageFont

FRAME_WIDTH = 1280
FRAME_HEIGHT = 720
BYTES_PER_PIXEL = 4
FRAME_SIZE = FRAME_WIDTH * FRAME_HEIGHT * BYTES_PER_PIXEL  # 3,686,400 bytes
FEED_HDR = 4096
FEED_MAGIC = b"G80IBOXF"

DEFAULT_HOST = "172.16.0.100"
DEFAULT_PORT = 5299
DEFAULT_FB = "/dev/graphics/fb0"
FALLBACK_FB = "/dev/fb0"
DEFAULT_FPS = 30
DEFAULT_TOUCH_PORT = 5277

ASSETS_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "assets")

logger = logging.getLogger("ibox_framed")


def generate_test_pattern(frame_index=0) -> bytes:
    """Generates synthetic 1280x720 BGRX test pattern for testing."""
    im = Image.new("RGB", (FRAME_WIDTH, FRAME_HEIGHT), (16, 20, 26))
    draw = ImageDraw.Draw(im)
    draw.rectangle([0, 0, FRAME_WIDTH, 70], fill=(24, 32, 45))
    pulse = (frame_index * 10) % (FRAME_WIDTH - 200)
    draw.rectangle([pulse, FRAME_HEIGHT - 30, pulse + 200, FRAME_HEIGHT - 10], fill=(42, 130, 228))
    r, g, b = im.split()
    return Image.merge("RGBX", (b, g, r, Image.new("L", im.size, 255))).tobytes()


class AppGridRenderer:
    """Renders authentic OEM iBox UI screens at 1280x720."""

    APPS = [
        ("Download Center", "hom_ico_download.png", 207),
        ("Settings", "download_setting.png", 214),
        ("Diagnostics", "diagnostics.png", 199),
        ("Location Sharing", "gis_safety.png", 194),
        ("Engineering Mode", "eng_mode.png", 223),
        ("Modem Info", "modem_eng.png", 215),
        ("File Explorer", "file_explorer.png", 224),
        ("Wi-Fi Settings", "download_setting.png", 212),
        ("All Menu", "hom_ico_app_nor.png", 180),
    ]

    COLS = [240, 640, 1040]
    ROWS = [265, 435, 605]
    CARD_W = 340
    CARD_H = 140

    def __init__(self, assets_dir: str = ASSETS_DIR):
        self.assets_dir = assets_dir
        self.current_mode = 193  # 193 = DownloadMenu
        self.selected_cell = None
        self.last_tap_time = 0.0

        # Load OEM fonts
        regular_font_path = os.path.join(self.assets_dir, "IBOX_Regular.ttf")
        bold_font_path = os.path.join(self.assets_dir, "IBOX_Bold.ttf")

        try:
            self.font_title = ImageFont.truetype(bold_font_path, 30)
            self.font_label = ImageFont.truetype(regular_font_path, 20)
            self.font_desc = ImageFont.truetype(regular_font_path, 16)
            self.font_screen_title = ImageFont.truetype(bold_font_path, 34)
            self.font_mono = ImageFont.truetype(regular_font_path, 18)
        except (OSError, IOError):
            # Fallback to system fonts
            self.font_title = ImageFont.load_default()
            self.font_label = ImageFont.load_default()
            self.font_desc = ImageFont.load_default()
            self.font_screen_title = ImageFont.load_default()
            self.font_mono = ImageFont.load_default()

        # Cache base images
        self._load_assets()

    def _load_assets(self):
        """Loads and pre-resizes frequently used OEM assets."""
        self.bg_main = None
        self.title_bg = None
        self.tit_icon = None
        self.setting_icon = None
        self.back_btn = None
        self.bt_line = None
        self.cached_icons = {}

        bg_path = os.path.join(self.assets_dir, "hom_bg_main.png")
        if os.path.exists(bg_path):
            try:
                self.bg_main = Image.open(bg_path).convert("RGB")
            except Exception:
                pass

        if self.bg_main is None:
            # Fallback procedural textured background
            self.bg_main = Image.new("RGB", (FRAME_WIDTH, FRAME_HEIGHT), (16, 20, 26))

        title_bg_path = os.path.join(self.assets_dir, "bg_title.png")
        if os.path.exists(title_bg_path):
            try:
                t = Image.open(title_bg_path).convert("RGBA")
                self.title_bg = t.resize((FRAME_WIDTH, 72))
            except Exception:
                pass

        icon_paths = {
            "tit_app": ("hom_ico_tit_app.png", (40, 40)),
            "setting": ("download_setting.png", (50, 50)),
            "back": ("btn_title_back_n.png", (115, 60)),
            "bt_line": ("btn_title_bt_line.png", (FRAME_WIDTH, 2)),
        }
        for k, (fn, sz) in icon_paths.items():
            p = os.path.join(self.assets_dir, fn)
            if os.path.exists(p):
                try:
                    img = Image.open(p).convert("RGBA")
                    setattr(self, k, img.resize(sz))
                except Exception:
                    pass

        # Preload app icons
        for _, icon_name, _ in self.APPS:
            if icon_name not in self.cached_icons:
                p = os.path.join(self.assets_dir, icon_name)
                if os.path.exists(p):
                    try:
                        im = Image.open(p).convert("RGBA")
                        self.cached_icons[icon_name] = im.resize((70, 70))
                    except Exception:
                        pass

    def render_title_bar(self, im: Image.Image, draw: ImageDraw.ImageDraw, title: str):
        """Draws the OEM title bar placed below DIS status bar (top=93)."""
        if self.title_bg:
            im.paste(self.title_bg, (0, 93), self.title_bg)
        else:
            draw.rectangle([0, 93, FRAME_WIDTH, 165], fill=(20, 28, 40))

        if hasattr(self, "tit_app") and self.tit_app:
            im.paste(self.tit_app, (45, 109), self.tit_app)

        draw.text((100, 111), title, font=self.font_title, fill=(240, 244, 250))

        if hasattr(self, "setting") and self.setting:
            im.paste(self.setting, (1080, 104), self.setting)

        if hasattr(self, "back") and self.back:
            im.paste(self.back, (1150, 99), self.back)

        if hasattr(self, "bt_line") and self.bt_line:
            im.paste(self.bt_line, (0, 165), self.bt_line)
        else:
            draw.line([(0, 165), (FRAME_WIDTH, 165)], fill=(60, 80, 110), width=2)

    def render_app_grid(self) -> Image.Image:
        """Renders Mode 193: HKMC_DownloadMenu 3x3 App List grid."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)

        self.render_title_bar(im, draw, "Applications")

        for idx, (label, icon_name, mode_id) in enumerate(self.APPS):
            c = self.COLS[idx % 3]
            r = self.ROWS[idx // 3]
            cx, cy = c - self.CARD_W // 2, r - self.CARD_H // 2

            is_selected = (self.selected_cell == idx)
            fill_color = (35, 48, 70, 230) if is_selected else (22, 28, 38, 180)
            outline_color = (70, 140, 240, 255) if is_selected else (50, 65, 85, 200)
            border_w = 3 if is_selected else 1

            # Rounded card cell
            draw.rounded_rectangle(
                [cx, cy, cx + self.CARD_W, cy + self.CARD_H],
                radius=12,
                fill=fill_color,
                outline=outline_color,
                width=border_w,
            )

            icon_img = self.cached_icons.get(icon_name)
            if icon_img:
                im.paste(icon_img, (c - 35, r - 52), icon_img)
            else:
                draw.rectangle([c - 30, r - 45, c + 30, r + 15], fill=(45, 60, 85))

            # Label
            try:
                bbox = draw.textbbox((0, 0), label, font=self.font_label)
                w_text = bbox[2] - bbox[0]
            except AttributeError:
                w_text = len(label) * 10
            draw.text((c - w_text // 2, r + 26), label, font=self.font_label, fill=(225, 232, 242))

        return im

    def render_wifi_settings(self) -> Image.Image:
        """Renders Mode 212: Wi-Fi Settings screen."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)
        self.render_title_bar(im, draw, "Wi-Fi Settings")

        # Main panel
        draw.rounded_rectangle([60, 190, 1220, 680], radius=16, fill=(22, 28, 38, 200), outline=(50, 65, 85), width=2)
        draw.text((100, 220), "Wi-Fi Network Configuration", font=self.font_screen_title, fill=(240, 245, 255))
        draw.line([(100, 270), (1180, 270)], fill=(40, 55, 75), width=2)

        items = [
            ("Wi-Fi Status", "Connected (Infrastructure Mode)", (80, 220, 120)),
            ("SSID", "Genesis-Internal-AP", (220, 230, 245)),
            ("MAC Address", "00:11:20:00:00:01", (180, 195, 215)),
            ("IP Address", "172.16.0.101 / 255.255.0.0", (180, 195, 215)),
            ("Gateway", "172.16.0.1", (180, 195, 215)),
            ("Wi-Fi ADB Daemon", "LISTENING on port 31594 (adbd active)", (70, 180, 255)),
        ]

        y = 300
        for label, val, color in items:
            draw.text((120, y), label, font=self.font_label, fill=(160, 175, 195))
            draw.text((450, y), val, font=self.font_mono, fill=color)
            y += 55

        return im

    def render_diagnostics(self) -> Image.Image:
        """Renders Mode 199: Vehicle Diagnostics screen."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)
        self.render_title_bar(im, draw, "Vehicle Diagnostics")

        draw.rounded_rectangle([60, 190, 1220, 680], radius=16, fill=(22, 28, 38, 200), outline=(50, 65, 85), width=2)
        draw.text((100, 220), "Telematics Unit (iBox E400) Status", font=self.font_screen_title, fill=(240, 245, 255))
        draw.line([(100, 270), (1180, 270)], fill=(40, 55, 75), width=2)

        diag_items = [
            ("ECU Model", "iBox E400 (Freescale i.MX53 ARD)"),
            ("Operating System", "Android 2.3.4 Gingerbread (API 10)"),
            ("Software Version", "PR_DH_NA E400 20230627"),
            ("Diagnostic Status", "All 14 Systems Normal - No DTCs Stored"),
            ("MOST Bus State", "LOCKED / Optical Network Active (172.16.0.101)"),
            ("Cellular Modem", "LTE Ready / Signal: -78 dBm (Excellent)"),
        ]

        y = 300
        for label, val in diag_items:
            draw.text((120, y), label, font=self.font_label, fill=(160, 175, 195))
            draw.text((450, y), val, font=self.font_mono, fill=(100, 220, 140))
            y += 55

        return im

    def render_engineering_mode(self) -> Image.Image:
        """Renders Mode 223: Engineering Mode screen."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)
        self.render_title_bar(im, draw, "iBox Engineering Mode")

        draw.rounded_rectangle([60, 190, 1220, 680], radius=16, fill=(22, 28, 38, 200), outline=(50, 65, 85), width=2)
        draw.text((100, 220), "Engineering Diagnostics & USB Tools", font=self.font_screen_title, fill=(255, 200, 70))
        draw.line([(100, 270), (1180, 270)], fill=(40, 55, 75), width=2)

        eng_items = [
            "1. Version Info & Build Manifest (E400 20230627)",
            "2. USB Copy & Log Exfiltration",
            "3. Variant Coding (DH / North America 17)",
            "4. Module Self-Test & Loopback Verification",
            "5. MediaLB / MOST150 Driver Diagnostics",
            "6. Security & App Whitelist Controller (secctl)",
        ]

        y = 305
        for item in eng_items:
            draw.text((120, y), item, font=self.font_label, fill=(230, 240, 250))
            y += 54

        return im

    def render_app_settings(self) -> Image.Image:
        """Renders Mode 214: Application Settings screen."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)
        self.render_title_bar(im, draw, "Application Settings")

        draw.rounded_rectangle([60, 190, 1220, 680], radius=16, fill=(22, 28, 38, 200), outline=(50, 65, 85), width=2)
        draw.text((100, 220), "Manage Applications", font=self.font_screen_title, fill=(240, 245, 255))
        draw.line([(100, 270), (1180, 270)], fill=(40, 55, 75), width=2)

        settings = [
            ("Auto App Update", "Enabled via Bluelink / Wi-Fi"),
            ("Application Storage", "1.8 GB Free / 2.0 GB Total"),
            ("Sideloading Policy", "Allow Verified OEM Signed APKs"),
            ("Driving Regulation Policy", "Apps Enabled in Park / DRS in Drive"),
        ]

        y = 320
        for k, v in settings:
            draw.text((120, y), k, font=self.font_label, fill=(160, 175, 195))
            draw.text((500, y), v, font=self.font_mono, fill=(220, 235, 250))
            y += 65

        return im

    def render_download_center(self) -> Image.Image:
        """Renders Mode 207: Download Center (HKMC_AppStore_pr)."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)
        self.render_title_bar(im, draw, "Download Center")

        draw.rounded_rectangle([60, 190, 1220, 680], radius=16, fill=(22, 28, 38, 200), outline=(50, 65, 85), width=2)
        draw.text((100, 220), "Genesis Connected Services App Catalog", font=self.font_screen_title, fill=(240, 245, 255))
        draw.line([(100, 270), (1180, 270)], fill=(40, 55, 75), width=2)

        apps = [
            ("HKMC_DownloadMenu_pr", "v1.0.4 - Installed & Active", (100, 220, 140)),
            ("HKMC_TAppVRM_pr (Diagnostics)", "v2.1.0 - Installed & Active", (100, 220, 140)),
            ("HKMC_EngineerMode", "v1.8.2 - Installed & Active", (100, 220, 140)),
            ("Genesis Streaming Media", "v3.0.1 - Update Available", (255, 200, 70)),
            ("Offline Navigation POI Database", "2023.Q2 - Ready to Install", (70, 180, 255)),
        ]

        y = 300
        for name, status, col in apps:
            draw.text((120, y), name, font=self.font_label, fill=(220, 235, 250))
            draw.text((600, y), status, font=self.font_mono, fill=col)
            y += 55

        return im

    def render_modem_info(self) -> Image.Image:
        """Renders Mode 215: Modem Info & Baseband Status."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)
        self.render_title_bar(im, draw, "Telematics Modem Status")

        draw.rounded_rectangle([60, 190, 1220, 680], radius=16, fill=(22, 28, 38, 200), outline=(50, 65, 85), width=2)
        draw.text((100, 220), "Cellular & Baseband Architecture", font=self.font_screen_title, fill=(240, 245, 255))
        draw.line([(100, 270), (1180, 270)], fill=(40, 55, 75), width=2)

        info = [
            ("Modem Model", "Sierra Wireless AirPrime / Qualcomm MDM6600"),
            ("Firmware Version", "14.05.02.00_L10 (3G/LTE Telematics)"),
            ("IMEI", "356891048291042"),
            ("ICCID", "89014103211118559283"),
            ("Network Operator", "AT&T Mobility (Roaming Allowed)"),
            ("Signal & Service", "CS/PS Attached / Signal: -78 dBm"),
        ]

        y = 300
        for k, v in info:
            draw.text((120, y), k, font=self.font_label, fill=(160, 175, 195))
            draw.text((450, y), v, font=self.font_mono, fill=(100, 220, 140))
            y += 55

        return im

    def render_file_explorer(self) -> Image.Image:
        """Renders Mode 224: File Explorer / eMMC Partition Structure."""
        im = self.bg_main.copy()
        draw = ImageDraw.Draw(im)
        self.render_title_bar(im, draw, "iBox Storage Explorer")

        draw.rounded_rectangle([60, 190, 1220, 680], radius=16, fill=(22, 28, 38, 200), outline=(50, 65, 85), width=2)
        draw.text((100, 220), "eMMC Flash Partitions (/dev/block/mmcblk0)", font=self.font_screen_title, fill=(240, 245, 255))
        draw.line([(100, 270), (1180, 270)], fill=(40, 55, 75), width=2)

        partitions = [
            ("p1 /firmware", "32 MB (vfat ro) - i.MX53 Boot & Kernel zImage"),
            ("p2 /cache", "512 MB (ext4 rw) - Telematics OTA Staging"),
            ("p5 /system", "512 MB (ext4 ro) - Android 2.3.4 SYS.NA.230627"),
            ("p6 /media", "3.8 GB (ext4 rw) - User Media & Maps Cache"),
            ("p8 /data", "2.0 GB (ext4 rw) - Applications & Configuration"),
        ]

        y = 305
        for part, desc in partitions:
            draw.text((120, y), part, font=self.font_mono, fill=(70, 180, 255))
            draw.text((400, y), desc, font=self.font_label, fill=(220, 235, 250))
            y += 55

        return im

    def render_update_error(self) -> Image.Image:
        """Renders Mode 303: Software Update Failure (stuck on dead PREMIER update, docs/28)."""
        im = Image.new("RGB", (FRAME_WIDTH, FRAME_HEIGHT), (15, 17, 22))
        draw = ImageDraw.Draw(im)

        # Title bar
        draw.rectangle([0, 0, FRAME_WIDTH, 140], fill=(25, 28, 36))
        draw.line([(0, 140), (FRAME_WIDTH, 140)], fill=(220, 60, 60), width=3)
        draw.text((80, 55), "Telematics System Update", font=self.font_title, fill=(240, 245, 255))

        # Main alert box
        draw.rounded_rectangle([140, 190, 1140, 640], radius=16, fill=(30, 25, 30), outline=(220, 60, 60), width=2)

        # Warning badge
        draw.rounded_rectangle([180, 230, 480, 290], radius=8, fill=(180, 40, 40))
        draw.text((200, 245), "UPDATE FAILED", font=self.font_screen_title, fill=(255, 255, 255))

        draw.text((180, 320), "Error Code: [303]", font=self.font_title, fill=(255, 120, 120))
        draw.text((180, 390), "Whole-file signature verification failed (GeneralSecurityException).", font=self.font_screen_title, fill=(220, 225, 235))
        draw.text((180, 440), "Stale flags present: /cache/recovery/update.cfg", font=self.font_mono, fill=(255, 180, 100))
        draw.text((180, 480), "New flashes blocked. Unwedge required before flashing.", font=self.font_label, fill=(180, 190, 205))

        draw.line([(180, 530), (1100, 530)], fill=(70, 50, 60), width=1)
        draw.text((180, 560), "Remedy: Clear /cache/recovery/update.cfg and reinstall corrected package.", font=self.font_label, fill=(130, 190, 255))
        return im

    def render_current_screen(self) -> Image.Image:
        """Renders the active screen based on self.current_mode."""
        if self.current_mode == 193:
            return self.render_app_grid()
        elif self.current_mode == 207:
            return self.render_download_center()
        elif self.current_mode == 212:
            return self.render_wifi_settings()
        elif self.current_mode == 199:
            return self.render_diagnostics()
        elif self.current_mode == 215:
            return self.render_modem_info()
        elif self.current_mode == 223:
            return self.render_engineering_mode()
        elif self.current_mode == 224:
            return self.render_file_explorer()
        elif self.current_mode == 214:
            return self.render_app_settings()
        elif self.current_mode == 303:
            return self.render_update_error()
        else:
            return self.render_app_grid()

    def get_frame_bgrx(self) -> bytes:
        """Renders current frame and converts to 1280x720 BGRX byte stream."""
        im = self.render_current_screen()
        r, g, b = im.split()
        return Image.merge("RGBX", (b, g, r, Image.new("L", im.size, 255))).tobytes()

    def handle_touch(self, x: float, y: float, action: str = "tap") -> Optional[int]:
        """Processes touch coordinates and returns triggered mode or None."""
        if action not in ("down", "tap", "click"):
            return None

        # Back button in title bar: (1130..1270, 93..165)
        if 1130 <= x <= 1270 and 93 <= y <= 165:
            logger.info("Touch on Back button -> returning to App Grid (Mode 193)")
            self.current_mode = 193
            self.selected_cell = None
            return 193

        # Settings button in title bar: (1060..1125, 93..165)
        if 1060 <= x <= 1125 and 93 <= y <= 165:
            logger.info("Touch on Settings icon -> Mode 214")
            self.current_mode = 214
            return 214

        # If on App Grid (Mode 193), check cell clicks
        if self.current_mode == 193:
            for idx, (label, icon_name, mode_id) in enumerate(self.APPS):
                c = self.COLS[idx % 3]
                r = self.ROWS[idx // 3]
                cx, cy = c - self.CARD_W // 2, r - self.CARD_H // 2
                if cx <= x <= cx + self.CARD_W and cy <= y <= cy + self.CARD_H:
                    logger.info("Touch on App [%s] (mode %d)", label, mode_id)
                    self.selected_cell = idx
                    self.current_mode = mode_id
                    return mode_id

        return None


class FrameDaemon:
    """Streams authentic 1280x720 BGRX frames to DIS via feed disk or TCP port 5299."""

    def __init__(
        self,
        host=DEFAULT_HOST,
        port=DEFAULT_PORT,
        fb_path=DEFAULT_FB,
        feed_disk=None,
        fps=DEFAULT_FPS,
        test_mode=False,
        touch_port=DEFAULT_TOUCH_PORT,
        verbose=False,
    ):
        self.host = host
        self.port = port
        self.fb_path = fb_path
        self.feed_disk = feed_disk
        self.fps = fps if fps > 0 else DEFAULT_FPS
        self.interval = 1.0 / self.fps
        self.test_mode = test_mode
        self.touch_port = touch_port
        self.verbose = verbose
        self.running = False
        self.fb_fd = None
        self.feed_fd = None
        self.seq = int(time.time()) & 0x3FFFFFFE or 2

        self.renderer = AppGridRenderer()
        self._touch_sock = None

    def _log(self, msg):
        if self.verbose:
            print(f"[ibox_framed.py] {msg}", flush=True)

    def write_feed_disk(self, pixels: bytes):
        """Writes 1280x720 frame to feed disk using the G80IBOXF protocol."""
        if not self.feed_disk:
            return
        if self.feed_fd is None:
            try:
                self.feed_fd = os.open(self.feed_disk, os.O_RDWR)
            except OSError as e:
                self._log(f"Failed opening feed disk {self.feed_disk}: {e}")
                return

        pad = (-len(pixels)) % FEED_HDR
        self.seq += 1
        hdr_odd = struct.pack("<8s5I", FEED_MAGIC, self.seq, 0, 0, FRAME_WIDTH, FRAME_HEIGHT).ljust(FEED_HDR, b"\0")
        os.pwrite(self.feed_fd, hdr_odd, 0)
        os.pwrite(self.feed_fd, pixels + b"\0" * pad, FEED_HDR)
        self.seq += 1
        hdr_even = struct.pack("<8s5I", FEED_MAGIC, self.seq, 0, 0, FRAME_WIDTH, FRAME_HEIGHT).ljust(FEED_HDR, b"\0")
        os.pwrite(self.feed_fd, hdr_even, 0)

    def read_frame(self, frame_index=0) -> bytes:
        """Returns 1280x720 BGRX raw frame."""
        if self.test_mode:
            return generate_test_pattern(frame_index)

        if self.fb_path and os.path.exists(self.fb_path):
            try:
                if self.fb_fd is None:
                    self.fb_fd = os.open(self.fb_path, os.O_RDONLY)
                os.lseek(self.fb_fd, 0, os.SEEK_SET)
                data = os.read(self.fb_fd, FRAME_SIZE)
                if len(data) == FRAME_SIZE:
                    return data
            except OSError:
                pass

        # Use OEM App Grid renderer
        return self.renderer.get_frame_bgrx()

    def start_touch_listener(self):
        """Starts UDP listener for carpanel / web mirror touch events."""
        try:
            self._touch_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self._touch_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            self._touch_sock.bind(("127.0.0.1", self.touch_port))

            def _listener():
                while self.running:
                    try:
                        data, _ = self._touch_sock.recvfrom(4096)
                        if not data:
                            continue
                        ev = json.loads(data.decode("utf-8", errors="replace"))
                        if "mode" in ev:
                            self.renderer.current_mode = int(ev["mode"])
                            self.renderer.selected_cell = None
                        elif "x" in ev and "y" in ev:
                            self.renderer.handle_touch(
                                float(ev["x"]), float(ev["y"]), ev.get("action", "tap")
                            )
                    except Exception:
                        pass

            t = threading.Thread(target=_listener, daemon=True)
            t.start()
            self._log(f"Touch listener bound on UDP 127.0.0.1:{self.touch_port}")
        except Exception as e:
            self._log(f"Failed to start touch listener: {e}")

    def run(self, max_frames=0):
        """Main loop: feeds frames to feed disk or TCP port 5299."""
        self.running = True
        frame_count = 0

        self.start_touch_listener()

        if self.feed_disk:
            self._log(f"Streaming App Grid to feed disk {self.feed_disk} at {self.fps} FPS")
            while self.running:
                t_start = time.time()
                frame_data = self.read_frame(frame_count)
                self.write_feed_disk(frame_data)
                frame_count += 1

                if max_frames > 0 and frame_count >= max_frames:
                    break

                to_sleep = self.interval - (time.time() - t_start)
                if to_sleep > 0:
                    time.sleep(to_sleep)

            return frame_count

        # TCP streaming mode
        self._log(f"Streaming App Grid to {self.host}:{self.port} at {self.fps} FPS")
        while self.running:
            sock = None
            try:
                sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                sock.connect((self.host, self.port))
                self._log("Connected to Head Unit display sink.")

                while self.running:
                    t_start = time.time()
                    frame_data = self.read_frame(frame_count)
                    sock.sendall(frame_data)
                    frame_count += 1

                    if max_frames > 0 and frame_count >= max_frames:
                        self.running = False
                        break

                    to_sleep = self.interval - (time.time() - t_start)
                    if to_sleep > 0:
                        time.sleep(to_sleep)
            except (socket.error, OSError) as e:
                if sock:
                    try:
                        sock.close()
                    except Exception:
                        pass
                if self.running:
                    time.sleep(1.0)
            finally:
                if sock:
                    try:
                        sock.close()
                    except Exception:
                        pass

        return frame_count

    def stop(self):
        self.running = False
        if self.feed_fd is not None:
            try:
                os.close(self.feed_fd)
            except Exception:
                pass
            self.feed_fd = None
        if self._touch_sock:
            try:
                self._touch_sock.close()
            except Exception:
                pass
            self._touch_sock = None


def main():
    parser = argparse.ArgumentParser(description="iBox Framebuffer Streamer & App Grid")
    parser.add_argument("--host", default=DEFAULT_HOST, help="Head Unit host")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help="Head Unit port")
    parser.add_argument("--feed-disk", help="Path to iboxfb.img feed disk")
    parser.add_argument("--touch-port", type=int, default=DEFAULT_TOUCH_PORT, help="UDP touch port")
    parser.add_argument("--fps", type=int, default=DEFAULT_FPS, help="Target FPS")
    parser.add_argument("--test", action="store_true", help="Force synthetic test pattern mode")
    parser.add_argument("--count", type=int, default=0, help="Frames to send before exiting")
    parser.add_argument("-v", "--verbose", action="store_true", help="Verbose log output")
    args = parser.parse_args()

    daemon = FrameDaemon(
        host=args.host,
        port=args.port,
        feed_disk=args.feed_disk,
        touch_port=args.touch_port,
        fps=args.fps,
        test_mode=args.test,
        verbose=args.verbose,
    )

    def sig_handler(signum, frame):
        daemon.stop()

    signal.signal(signal.SIGINT, sig_handler)
    signal.signal(signal.SIGTERM, sig_handler)

    daemon.run(max_frames=args.count)


if __name__ == "__main__":
    main()
