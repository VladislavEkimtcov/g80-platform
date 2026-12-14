#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""display_bridge.py — Touch & Display Bridge for G80 iBox ECU.

Receives touch coordinates and clicks from the DIS web mirror / carpanel
(UDP port 5277 or direct API) and relays them to the iBox Android input subsystem
via ADB:
    adb -s 172.16.0.101:31594 shell input tap X Y

Monitors the active screen state so touches are only forwarded when the iBox
screen is actively displayed on the Head Unit (e.g. AppIBox is foregrounded).
"""

import argparse
import json
import logging
import os
import socket
import subprocess
import sys
import threading
import time

SCREEN_WIDTH = 1280
SCREEN_HEIGHT = 720

DEFAULT_ADB_TARGET = "172.16.0.101:31594"
DEFAULT_TOUCH_PORT = 5277  # Matches carpanel.py --aa-port default

# Feed disk heartbeat mark (SHIMS R10 & aa_session.py)
# libv4l2_ibox.so updates G80IBOXS at offset 6MB while AppIBox is foregrounded
FEED_MARK_MAGIC = b"G80IBOXS"
FEED_MARK_OFFSET = 6 << 20  # 6,291,456 bytes
FEED_MARK_TIMEOUT = 2.5  # seconds

logger = logging.getLogger("display_bridge")


def default_adb_runner(cmd):
    """Executes ADB command via subprocess."""
    return subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
        text=True,
        timeout=5.0,
    )


class DisplayBridge:
    """Relays touch coordinates to the iBox input subsystem when active."""

    def __init__(
        self,
        adb_target=DEFAULT_ADB_TARGET,
        feed_disk=None,
        state_file=None,
        always_active=False,
        adb_runner=None,
        touch_port=DEFAULT_TOUCH_PORT,
    ):
        self.adb_target = adb_target
        self.feed_disk = feed_disk
        self.state_file = state_file
        self.always_active = always_active
        self.adb_runner = adb_runner or default_adb_runner
        self.touch_port = touch_port

        self._manual_active = False
        self._last_disk_mark = (b"", 0.0)
        self._touch_down = False
        self._running = False
        self._sock = None

    def set_active(self, active: bool):
        """Manually sets the active screen state."""
        self._manual_active = bool(active)

    def is_active(self) -> bool:
        """Determines whether iBox display is currently active on the Head Unit."""
        if self.always_active:
            return True
        if self._manual_active:
            return True

        # Check explicit state file if configured
        if self.state_file and os.path.exists(self.state_file):
            try:
                with open(self.state_file, "r") as f:
                    content = f.read().strip().lower()
                    if content in ("1", "true", "active", "on"):
                        return True
            except OSError:
                pass

        # Check feed disk mark if configured
        if self.feed_disk and os.path.exists(self.feed_disk):
            if self._check_feed_disk_mark():
                return True

        return False

    def _check_feed_disk_mark(self) -> bool:
        """Checks if libv4l2_ibox has marked the feed disk within FEED_MARK_TIMEOUT."""
        try:
            with open(self.feed_disk, "rb") as f:
                f.seek(FEED_MARK_OFFSET)
                blk = f.read(12)
        except OSError:
            return False

        if len(blk) < 8 or blk[:8] != FEED_MARK_MAGIC:
            return False

        now = time.time()
        # Look for changes or fresh timestamp
        if blk != self._last_disk_mark[0]:
            self._last_disk_mark = (blk, now)
            return True

        return (now - self._last_disk_mark[1]) < FEED_MARK_TIMEOUT

    def build_adb_tap_cmd(self, x: int, y: int) -> list:
        """Constructs the exact ADB tap command line."""
        clamped_x = max(0, min(SCREEN_WIDTH - 1, int(x)))
        clamped_y = max(0, min(SCREEN_HEIGHT - 1, int(y)))
        return [
            "adb",
            "-s",
            self.adb_target,
            "shell",
            "input",
            "tap",
            str(clamped_x),
            str(clamped_y),
        ]

    def forward_touch(self, x: float, y: float, action: str = "tap") -> bool:
        """Forwards touch coordinates (X, Y) to iBox if active.

        Returns True if the touch was forwarded, False if ignored/inactive.
        """
        if not self.is_active():
            logger.debug(
                "Dropped touch at (%s, %s, %s): iBox screen not active", x, y, action
            )
            return False

        clamped_x = max(0, min(SCREEN_WIDTH - 1, int(x)))
        clamped_y = max(0, min(SCREEN_HEIGHT - 1, int(y)))
        cmd = self.build_adb_tap_cmd(clamped_x, clamped_y)

        logger.info(
            "Forwarding touch %s at (%d, %d) to iBox via ADB: %s",
            action,
            clamped_x,
            clamped_y,
            " ".join(cmd),
        )
        try:
            self.adb_runner(cmd)
            return True
        except Exception as e:
            logger.error("Failed to execute ADB touch command: %s", e)
            return False

    def handle_touch_event(self, ev: dict) -> bool:
        """Processes a touch event dictionary from carpanel / web mirror."""
        if "x" not in ev or "y" not in ev:
            return False

        x = float(ev["x"])
        y = float(ev["y"])
        action = ev.get("action", "tap")

        # In carpanel, a click sends 'down', optional 'move', then 'up'.
        # We trigger input tap on 'down' or 'tap' or 'click'.
        if action in ("down", "tap", "click"):
            self._touch_down = True
            return self.forward_touch(x, y, action=action)
        elif action == "up":
            self._touch_down = False
            return False
        elif action == "move":
            # Dragging: we do not spam input tap for move events
            return False

        return False

    def start_udp_listener(self, host="127.0.0.1", port=None, blocking=False):
        """Starts a UDP listener for incoming touch datagrams from carpanel."""
        port = self.touch_port if port is None else port
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            try:
                self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        self._sock.bind((host, port))
        self._running = True

        logger.info("Touch relay listening for carpanel events on UDP %s:%d", host, port)

        def _listen_loop():
            while self._running:
                try:
                    data, _ = self._sock.recvfrom(4096)
                    if not data:
                        continue
                    ev = json.loads(data.decode("utf-8", errors="replace"))
                    self.handle_touch_event(ev)
                except (socket.error, OSError):
                    break
                except Exception as e:
                    logger.debug("Error processing touch datagram: %s", e)

        if blocking:
            _listen_loop()
        else:
            t = threading.Thread(target=_listen_loop, daemon=True)
            t.start()
            return t

    def stop(self):
        """Stops the UDP listener."""
        self._running = False
        if self._sock:
            try:
                self._sock.close()
            except Exception:
                pass
            self._sock = None


def main():
    parser = argparse.ArgumentParser(description="iBox Display & Touch Bridge")
    parser.add_argument("--adb", default=DEFAULT_ADB_TARGET, help="ADB target (host:port)")
    parser.add_argument("--touch-port", type=int, default=DEFAULT_TOUCH_PORT, help="UDP touch port")
    parser.add_argument("--feed-disk", help="Path to iboxfb.img to monitor screen active state")
    parser.add_argument("--state-file", help="Path to state file indicating active screen")
    parser.add_argument("--active", action="store_true", help="Assume iBox is always active")
    parser.add_argument("-v", "--verbose", action="store_true", help="Verbose logging")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
    )

    bridge = DisplayBridge(
        adb_target=args.adb,
        feed_disk=args.feed_disk,
        state_file=args.state_file,
        always_active=args.active,
        touch_port=args.touch_port,
    )

    try:
        bridge.start_udp_listener(blocking=True)
    except KeyboardInterrupt:
        bridge.stop()


if __name__ == "__main__":
    main()
