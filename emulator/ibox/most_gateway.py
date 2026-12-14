#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""most_gateway.py — MOST Control Protocol Gateway for G80 iBox ECU.

Bridges D-Bus messages from the DIS Head Unit (local.CHMIAdaptor on /hmi)
to the iBox ECU over ADB.

Responsibilities:
1. Connects to DIS session D-Bus interface `local.CHMIAdaptor` on `/hmi`
   (service `com.dhavn.mostmanager.qtdbus`).
2. Intercepts `SetModeStatusIBOX(uint target, uint mode)`.
3. Triggers Android test broadcast via ADB:
   am broadcast -a com.hkmc.intent.action.AT_LAUNCH_APPLICATION --ei target 1 --ei global.mode <mode>
4. Relays `ModeStatusIBOX(target, mode)` and `SystemVisibilityHU(target, 64)` back to DIS
   so AppIBox is raised.
5. Emits `setModeError(target, mode)` if mode is an unregistered error mode.
6. Emits `SWVersionInfo` when `SWVersion_Get` is queried.
7. Supports standalone testing / mock mode without requiring a live D-Bus daemon.
"""

import argparse
import collections
import logging
import os
import subprocess
import sys
import time

DBUS_SERVICE = "com.dhavn.mostmanager.qtdbus"
DBUS_PATH = "/hmi"
DBUS_INTERFACE = "local.CHMIAdaptor"

DEFAULT_ADB_TARGET = "172.16.0.101:31594"
BROADCAST_INTENT = "com.hkmc.intent.action.AT_LAUNCH_APPLICATION"
DEFAULT_VISIBILITY_SOURCE = 64  # CSystemVisibility::DataIBox
DEFAULT_SW_VERSION = "PR_DH_NA E400 20230627"

# Modes not registered in MostModeManager.loadPackageInfo() (SHIMS.md R11 & ibox_most.c)
ERROR_MODES = {191, 194, 195, 198, 210, 213, 223}

logger = logging.getLogger("most_gateway")

DBusSignal = collections.namedtuple(
    "DBusSignal", ["name", "path", "interface", "args"]
)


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


class MostGateway:
    """MOST Control Protocol Gateway bridging D-Bus and iBox ADB."""

    def __init__(
        self,
        adb_target=DEFAULT_ADB_TARGET,
        visibility_source=DEFAULT_VISIBILITY_SOURCE,
        sw_version=DEFAULT_SW_VERSION,
        mock_mode=False,
        adb_runner=None,
    ):
        self.adb_target = adb_target
        self.visibility_source = int(visibility_source)
        self.sw_version = sw_version
        self.mock_mode = mock_mode
        self.adb_runner = adb_runner or default_adb_runner

        self.emitted_signals = []
        self.broadcast_history = []
        self.current_mode = None
        self.current_target = None
        self.dbus_conn = None

    def build_adb_broadcast_cmd(self, mode: int, target: int = 1) -> list:
        """Builds the exact ADB broadcast command to launch an app on iBox."""
        return [
            "adb",
            "-s",
            self.adb_target,
            "shell",
            "am",
            "broadcast",
            "-a",
            BROADCAST_INTENT,
            "--ei",
            "target",
            str(int(target)),
            "--ei",
            "global.mode",
            str(int(mode)),
        ]

    def execute_adb_broadcast(self, mode: int, target: int = 1):
        """Triggers the Android test broadcast via ADB."""
        cmd = self.build_adb_broadcast_cmd(mode, target=target)
        logger.info("Executing iBox ADB broadcast: %s", " ".join(cmd))
        self.broadcast_history.append((mode, target, cmd))
        try:
            return self.adb_runner(cmd)
        except Exception as e:
            logger.error("Failed executing ADB broadcast: %s", e)
            return None

    def emit_signal(self, name: str, *args):
        """Records and emits a D-Bus signal on /hmi local.CHMIAdaptor."""
        sig = DBusSignal(
            name=name, path=DBUS_PATH, interface=DBUS_INTERFACE, args=tuple(args)
        )
        self.emitted_signals.append(sig)
        logger.info(
            "Emitted D-Bus Signal: %s%s on %s [%s]",
            name,
            sig.args,
            DBUS_PATH,
            DBUS_INTERFACE,
        )

        if self.dbus_conn and not self.mock_mode:
            try:
                self._send_live_dbus_signal(sig)
            except Exception as e:
                logger.warning("Failed sending live D-Bus signal: %s", e)

        return sig

    def _send_live_dbus_signal(self, sig: DBusSignal):
        """Sends signal over active dbus-python connection if connected."""
        # Optional live dbus implementation
        try:
            import dbus

            # Construct signal on bus if dbus connection is active
            if hasattr(self.dbus_conn, "emit_signal"):
                self.dbus_conn.emit_signal(sig.path, sig.interface, sig.name, *sig.args)
        except ImportError:
            pass

    def assert_initial_presence(self):
        """Asserts iBox function block presence and connection status on MOST."""
        self.emit_signal("HMIFunctionBlockVisible", True)
        self.emit_signal("ConnectionStatusIBOX", 1)

    def handle_sw_version_get(self) -> dict:
        """Handles SWVersion_Get query from UISM."""
        sig = self.emit_signal("SWVersionInfo", self.sw_version, "")
        return {"status": "ok", "signal": sig.name, "args": sig.args}

    def handle_set_mode_status(self, target: int, mode: int) -> dict:
        """Handles SetModeStatusIBOX(target, mode) call from UISM.

        - If mode is in ERROR_MODES: emits setModeError(target, mode).
        - Otherwise:
          1. Triggers ADB test broadcast.
          2. Emits ModeStatusIBOX(target, mode).
          3. Emits SystemVisibilityHU(target, visibility_source) so AppIBox is raised.
        """
        target = int(target)
        mode = int(mode)

        if mode in ERROR_MODES:
            logger.warning(
                "SetModeStatusIBOX: mode %d is an unregistered error mode", mode
            )
            sig = self.emit_signal("setModeError", target, mode)
            return {
                "status": "error",
                "mode": mode,
                "target": target,
                "signal": sig.name,
                "args": sig.args,
            }

        # Valid mode: trigger ADB launch broadcast
        self.execute_adb_broadcast(mode=mode, target=1)

        # Relay ModeStatusIBOX and SystemVisibilityHU back to DIS
        sig_mode = self.emit_signal("ModeStatusIBOX", target, mode)
        sig_vis = self.emit_signal(
            "SystemVisibilityHU", target, self.visibility_source
        )

        self.current_mode = mode
        self.current_target = target

        return {
            "status": "ok",
            "mode": mode,
            "target": target,
            "signals": [sig_mode.name, sig_vis.name],
        }

    def filter_and_dispatch(
        self, member: str, path: str, interface: str, args: tuple
    ) -> bool:
        """Filters incoming D-Bus calls and dispatches to handler.

        Returns True if handled, False otherwise.
        """
        if path != DBUS_PATH:
            return False

        if interface and interface != DBUS_INTERFACE:
            return False

        if member == "SetModeStatusIBOX":
            if len(args) >= 2:
                self.handle_set_mode_status(args[0], args[1])
                return True
            logger.warning("SetModeStatusIBOX called with insufficient args: %s", args)
            return False

        if member == "SWVersion_Get":
            self.handle_sw_version_get()
            return True

        return False

    def start_dbus(self):
        """Attaches to live D-Bus session if available, else enables mock mode."""
        try:
            import dbus

            bus = dbus.SessionBus()
            self.dbus_conn = bus
            logger.info("Connected to live session D-Bus daemon.")
            self.assert_initial_presence()
            return True
        except Exception as e:
            logger.info(
                "Live D-Bus not available (%s); operating in mock mode.", e
            )
            self.mock_mode = True
            self.assert_initial_presence()
            return False


def main():
    parser = argparse.ArgumentParser(description="MOST Control Protocol Gateway")
    parser.add_argument("--adb", default=DEFAULT_ADB_TARGET, help="ADB target (host:port)")
    parser.add_argument("--mock", action="store_true", help="Run in mock mode without D-Bus daemon")
    parser.add_argument("--mode", type=int, help="Simulate SetModeStatusIBOX mode directly")
    parser.add_argument("--target", type=int, default=1, help="Simulate target display ID")
    parser.add_argument("-v", "--verbose", action="store_true", help="Verbose logging")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
    )

    gateway = MostGateway(adb_target=args.adb, mock_mode=args.mock)

    if args.mode is not None:
        print(f"Simulating SetModeStatusIBOX(target={args.target}, mode={args.mode})")
        res = gateway.handle_set_mode_status(target=args.target, mode=args.mode)
        print(f"Result: {res}")
        print(f"Emitted Signals: {gateway.emitted_signals}")
        return

    gateway.start_dbus()
    print("MOST Control Gateway initialized. Press Ctrl+C to exit.")
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
