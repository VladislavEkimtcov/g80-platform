#!/usr/bin/env python3
"""gps_sim.py: stand-in for the G80 OEM GPS/DR receiver (host side of /dev/ttyPCH1).

The guest's /dev/ttyPCH1 (bound by g80emu_gps.ko to QEMU's second pci-serial at
02:09.0) connects over TCP to 127.0.0.1:4564 (default for instance 1). It speaks
both the OEM HIPPO binary framing used by DHAVN_GPSset / AppGPS / AppNavi
(libiEngine2 CHIPPOParser) and optional NMEA-0183 sentences (--proto nmea).

HIPPO binary protocol (verified against DHAVN_GPSset & libiEngine2.so):
  - SOF = 0x81, EOM = 0x82, escape = 0x80 (bytes 0x80..0x83 inside body/cs are
    emitted as [0x80, b & 0x7f]; mod-256 sum of all wire bytes == 0).
  - DHAVN_GPSset setup requests: 0x81 0x01 0x70 <0x60|0x51> ... -> ACK
    0x81 0x10 0x00 0x70 <0x60|0x51> 0x01 <cs> 0x82.
  - Periodic 1 Hz fixes:
      * 0x30 0x02 (FFixWithRawDRMsg, 51 B), the one AppNavi positions the car by
      * 0x31 0x02 (GpsFixMsgEx, 43 B)
      * 0x32 0x01 (UtcConstelSum, 23 B)
    These lengths are what the parser counts: 0x81, body, checksum and 0x82, unstuffed.
    So `body` below is 3 bytes shorter, and body[n] is byte n + 1 of the parser's message.

Standard library only. Run with: python3 -I emulator/gps_sim.py
"""
import argparse
import math
import socket
import struct
import sys
import threading
import time


def hippo_frame(raw_body):
    """Build checksummed, 0x80-stuffed HIPPO frame from body [code, subcode, ...].

    `raw_body` is bytes starting AFTER 0x81 and ending BEFORE checksum & 0x82.
    """
    cs = (-((0x81 + sum(raw_body) + 0x82) & 0xFF)) & 0xFF
    out = bytearray([0x81])
    for b in list(raw_body) + [cs]:
        if 0x80 <= b <= 0x83:
            out.append(0x80)
            out.append(b & 0x7F)
        else:
            out.append(b)
    out.append(0x82)
    return bytes(out)


def encode_gps_fix_ex(lat_deg, lon_deg, heading_deg=90.0, speed_mps=30.0,
                      height_m=150, fix_flags=0x11, tow_ms=0):
    """Encode the 43-byte GpsFixMsgEx (code=0x31, subcode=0x02) per libiEngine2.so.

    Unstuffed offsets (40 bytes body):
      body[0] = 0x31 (code)
      body[1] = 0x02 (subcode: 0x02 = GpsFixMsgEx / 3102; 0x01 = GpsFixMsg / 3101)
      body[2..5] = tow_ms (<I)
      body[6] = 0x00
      body[7] = fix_flags (0x11 = 3D fix)
      body[8..11] = lat_i (<i, signed 32-bit: lat * 2^31 / 180)
      body[12..15] = lon_i (<i, signed 32-bit: lon * 2^31 / 180)
      body[16..17] = height_i16 (<h, signed 16-bit)
      body[18..19] = head_u16 (<H, (deg % 360) * 32768 / 180)
      body[20..21] = speed_u16 (<H, cm/s = speed_mps * 100)
      body[22..39] = 18 bytes padding
    """
    lat_i = int(round(lat_deg * (1 << 31) / 180.0))
    lon_i = int(round(lon_deg * (1 << 31) / 180.0))
    head_u16 = int(round((heading_deg % 360.0) * 32768.0 / 180.0)) & 0xFFFF
    speed_u16 = int(round(max(0.0, speed_mps) * 100.0)) & 0xFFFF
    height_i16 = int(round(height_m)) & 0xFFFF
    body = bytearray(40)
    body[0] = 0x31
    body[1] = 0x02
    struct.pack_into("<I", body, 2, tow_ms & 0xFFFFFFFF)
    body[7] = fix_flags & 0xFF
    struct.pack_into("<iihHH", body, 8, lat_i, lon_i, height_i16, head_u16, speed_u16)
    return hippo_frame(body)


def encode_fix_with_raw_dr(lat_deg, lon_deg, heading_deg=90.0, speed_mps=30.0,
                           height_m=150, status_byte=0x15, tow_ms=0, moved_cm=0):
    """Encode the 51-byte FFixWithRawDRMsg (code=0x30, subcode=0x02) per libiEngine2.so.

    Consumed directly by CPositionMgr in dead-reckoning mode when
    GetUseGpsPosInHippo() is FALSE (the OEM default). Unstuffed offsets (48 bytes body):
      body[0] = 0x30 (code)
      body[1] = 0x02 (subcode: 0x02 = FFixWithRawDRMsg / 3002)
      body[2] = status0 (bit 0: without it CMM::DoMapMatching skips the message; bit 2 = DR fix
                valid 0x04; bit 4 = valid nav fix 0x10 -> 0x15)
      body[3] = status1 (bit 1 = REVERSE gear 0x02: set, the matched point stays behind; bit 3 = heading
                valid 0x08; bit 6 = the distance in body[25..26] counts 0x40 -> 0x48)
      body[4] = 0x00
      body[5..8] = tow_ms (<I)
      body[9..12] = lat_i (<i, signed 32-bit: lat * 2^31 / 180)
      body[13..16] = lon_i (<i, signed 32-bit: lon * 2^31 / 180)
      body[17..18] = height_i16 (<h, signed 16-bit)
      body[19..20] = head_u16 (<H, (deg % 360) * 32768 / 180)
      body[21..22] = speed_u16 (<H, cm/s = speed_mps * 100)
      body[23..24] = position error (<H; 0 = not given)
      body[25..26] = distance since the last message (<h, cm, negative = backwards). The map matching moves the
                     car by this when status1 bit 6 is set, otherwise by the coordinates
      body[27..47] = 21 bytes padding (among them the wheel pulses at 46..47)
    """
    lat_i = int(round(lat_deg * (1 << 31) / 180.0))
    lon_i = int(round(lon_deg * (1 << 31) / 180.0))
    head_u16 = int(round((heading_deg % 360.0) * 32768.0 / 180.0)) & 0xFFFF
    speed_u16 = int(round(max(0.0, speed_mps) * 100.0)) & 0xFFFF
    height_i16 = int(round(height_m)) & 0xFFFF
    body = bytearray(48)
    body[0] = 0x30
    body[1] = 0x02
    body[2] = status_byte & 0xFF
    body[3] = 0x48
    struct.pack_into("<I", body, 5, tow_ms & 0xFFFFFFFF)
    struct.pack_into("<iihHH", body, 9, lat_i, lon_i, height_i16, head_u16, speed_u16)
    struct.pack_into("<h", body, 25, max(-32768, min(32767, int(moved_cm))))
    return hippo_frame(body)


def encode_utc_constel(t_gm):
    """Encode the 23-byte UtcConstelSum (code=0x32, subcode=0x01) per libiEngine2.so.

    Unstuffed offsets (20 bytes body):
      body[0] = 0x32
      body[1] = 0x01
      body[2..3] = Year (<H)
      body[4] = Month (1..12)
      body[5] = Day (1..31)
      body[6] = Hour (0..23)
      body[7] = Minute (0..59)
      body[8] = Second (0..59)
      body[9..19] = 11 bytes padding
    """
    body = bytearray(20)
    body[0] = 0x32
    body[1] = 0x01
    struct.pack_into("<HBBBBB", body, 2,
                     t_gm.tm_year, t_gm.tm_mon, t_gm.tm_mday,
                     t_gm.tm_hour, t_gm.tm_min, t_gm.tm_sec)
    return hippo_frame(body)


def encode_ack_70(sub_cmd, status=0):
    """ACK expected by DHAVN_GPSset / libiEngine2 (status=0 OK): [0x81, 0x10, 0x01, 0x70, sub_cmd, status, cs, 0x82]."""
    return hippo_frame([0x10, 0x01, 0x70, sub_cmd & 0xFF, status & 0xFF])


def nmea_line(sentence):
    cs = 0
    for ch in sentence.encode("ascii"):
        cs ^= ch
    return ("$%s*%02X\r\n" % (sentence, cs)).encode("ascii")


def encode_nmea_pair(lat_deg, lon_deg, heading_deg, speed_mps, height_m, t_gm):
    def dm(val, pos, neg):
        hemi = pos if val >= 0 else neg
        a = abs(val)
        d = int(a)
        m = (a - d) * 60.0
        return d, m, hemi

    la_d, la_m, la_h = dm(lat_deg, "N", "S")
    lo_d, lo_m, lo_h = dm(lon_deg, "E", "W")
    hms = "%02d%02d%02d" % (t_gm.tm_hour, t_gm.tm_min, t_gm.tm_sec)
    dmy = "%02d%02d%02d" % (t_gm.tm_mday, t_gm.tm_mon, t_gm.tm_year % 100)
    knots = speed_mps * 1.9438444924406
    gga = "GPGGA,%s,%02d%07.4f,%s,%03d%07.4f,%s,1,08,0.9,%.1f,M,0.0,M,," % (
        hms, la_d, la_m, la_h, lo_d, lo_m, lo_h, height_m)
    rmc = "GPRMC,%s,A,%02d%07.4f,%s,%03d%07.4f,%s,%.2f,%.1f,%s,,A" % (
        hms, la_d, la_m, la_h, lo_d, lo_m, lo_h, knots, heading_deg % 360.0, dmy)
    return nmea_line(gga) + nmea_line(rmc)


def unstuff_hippo(wire_frame):
    """Strip 0x81/0x82 and unescape 0x80 pairs; return interior bytes (up to cs)."""
    raw = bytearray()
    i = 1
    end = len(wire_frame) - 1
    while i < end:
        b = wire_frame[i]
        if b == 0x80 and i + 1 < end:
            raw.append(wire_frame[i + 1] | 0x80)
            i += 2
        else:
            raw.append(b)
            i += 1
    return bytes(raw)


class GPSSim:
    def __init__(self, args):
        self.args = args
        self.log_lock = threading.Lock()
        self.tx_lock = threading.Lock()
        self.sock = None
        self.log_fp = open(args.log, "a", buffering=1) if args.log else None
        self.t0 = time.monotonic()
        self.cur_lat = args.lat
        self.cur_lon = args.lon
        self.cur_t = self.t0

    def log(self, msg):
        line = "%s %s\n" % (time.strftime("%H:%M:%S"), msg)
        with self.log_lock:
            sys.stdout.write(line)
            sys.stdout.flush()
            if self.log_fp:
                self.log_fp.write(line)
                self.log_fp.flush()

    def send_bytes(self, data):
        with self.tx_lock:
            s = self.sock
            if not s:
                return False
            try:
                s.sendall(data)
                return True
            except OSError as e:
                self.log("tx error: %s" % e)
                return False

    def current_state(self):
        """Return (lat, lon, heading_deg, speed_mps) integrating optional --route legs."""
        now_t = time.monotonic()
        dt = max(0.0, now_t - self.cur_t)
        self.cur_t = now_t
        t = now_t - self.t0
        if self.args.stationary:
            return self.args.lat, self.args.lon, self.args.heading, 0.0
        if self.args.ctl:
            # live steering (docs/43 4.1e): the file holds "<heading_deg> <speed_mps> [<lat> <lon>]";
            # a lat/lon pair teleports once (the file is rewritten without it by the caller)
            try:
                f = open(self.args.ctl).read().split()
                hdg, spd = float(f[0]), float(f[1])
                if len(f) >= 4 and (float(f[2]), float(f[3])) != getattr(self, "_jump", None):
                    self._jump = (float(f[2]), float(f[3]))
                    self.cur_lat, self.cur_lon = self._jump
            except (OSError, ValueError, IndexError):
                hdg, spd = self.args.heading, 0.0
            rad = math.radians(hdg)
            dist = spd * dt
            self.cur_lat += (dist * math.cos(rad)) / 111195.0
            self.cur_lon += (dist * math.sin(rad)) / (111195.0 * max(0.1, math.cos(math.radians(self.cur_lat))))
            return self.cur_lat, self.cur_lon, hdg, spd
        if self.args.route == "square":
            # 4 legs of 12 s each: East -> South -> West -> Stopped (loops cleanly on long runs)
            phase = int(t) % 48
            if phase < 12:
                hdg, spd = 90.0, 20.0
            elif phase < 24:
                hdg, spd = 180.0, 20.0
            elif phase < 36:
                hdg, spd = 270.0, 20.0
            else:
                hdg, spd = 270.0, 0.0
        elif self.args.route == "spin":
            # a circle: the heading turns --spin-dps degrees a second at --speed-mps (docs/43 4.1e)
            hdg, spd = (self.args.heading + t * self.args.spin_dps) % 360.0, self.args.speed_mps
        else:
            hdg, spd = self.args.heading, self.args.speed_mps
        rad = math.radians(hdg)
        dist = spd * dt
        dlat = (dist * math.cos(rad)) / 111195.0
        dlon = (dist * math.sin(rad)) / (111195.0 * max(0.1, math.cos(math.radians(self.cur_lat))))
        self.cur_lat += dlat
        self.cur_lon += dlon
        return self.cur_lat, self.cur_lon, hdg, spd

    def handle_rx_frame(self, wire):
        interior = unstuff_hippo(wire)
        self.log("RX <- guest (%d B): %s" % (len(wire), wire.hex()))
        if len(interior) >= 3 and interior[0] == 0x01:
            ack = hippo_frame([0x10, 0x01, interior[1], interior[2], 0])
            self.send_bytes(ack)
            self.log("TX -> guest SET ACK cls 0x%02x sub 0x%02x (%d B): %s" % (
                interior[1], interior[2], len(ack), ack.hex()))
        elif len(interior) >= 3 and interior[0] == 0x02:
            cls_id = interior[1]
            sub_id = interior[2]
            if cls_id == 0x70:
                ack = encode_ack_70(sub_id, 0)
                self.send_bytes(ack)
                self.log("TX -> guest ACK 0x%02x (%d B): %s" % (sub_id, len(ack), ack.hex()))
            elif cls_id == 0x11 and sub_id == 0x01:
                resp = hippo_frame([0x11, 0x01, 0x0c, 0, 0, 0, 2, 0, 0, 0])
                self.send_bytes(resp)
                self.log("TX -> guest VersionReport (%d B): %s" % (len(resp), resp.hex()))
            elif cls_id == 0x12 and sub_id == 0x03:
                resp = hippo_frame([0x12, 0x03, 0x1d] + [0] * 24)
                self.send_bytes(resp)
                self.log("TX -> guest ProductReport (%d B): %s" % (len(resp), resp.hex()))
            elif cls_id == 0x12 and sub_id == 0x04:
                resp = hippo_frame([0x12, 0x04, 0x15] + [0] * 16)
                self.send_bytes(resp)
                self.log("TX -> guest HardwareReport (%d B): %s" % (len(resp), resp.hex()))
            elif cls_id == 0x21 and sub_id == 0x02:
                resp = hippo_frame([0x21, 0x02, 0x0e] + [0] * 9)
                self.send_bytes(resp)
                self.log("TX -> guest GNSSModeConfig (%d B): %s" % (len(resp), resp.hex()))
            elif cls_id == 0x16 and sub_id == 0x01:
                resp = hippo_frame([0x16, 0x01, 0x08, 0, 0])
                self.send_bytes(resp)
                self.log("TX -> guest HealthStatusReport (%d B): %s" % (len(resp), resp.hex()))
            elif cls_id == 0x16 and sub_id == 0x02:
                resp = hippo_frame([0x16, 0x02, 0x0e] + [0] * 9)
                self.send_bytes(resp)
                self.log("TX -> guest StartupReport (%d B): %s" % (len(resp), resp.hex()))
            else:
                resp = hippo_frame([0x10, 0x01, cls_id, sub_id, 0])
                self.send_bytes(resp)
                self.log("TX -> guest QUERY ACK cls 0x%02x sub 0x%02x (%d B): %s" % (
                    cls_id, sub_id, len(resp), resp.hex()))
        elif len(interior) >= 2 and interior[0] == 0x03:
            ack = hippo_frame([0x10, 0x03, interior[1], 0x00])
            self.send_bytes(ack)
            self.log("TX -> guest SYS ACK (%d B): %s" % (len(ack), ack.hex()))

    def rx_loop(self, sock):
        buf = bytearray()
        while True:
            try:
                chunk = sock.recv(1024)
            except OSError:
                break
            if not chunk:
                break
            buf.extend(chunk)
            while True:
                s_idx = buf.find(b"\x81")
                if s_idx < 0:
                    if len(buf) > 4096:
                        del buf[:-256]
                    break
                if s_idx > 0:
                    del buf[:s_idx]
                e_idx = buf.find(b"\x82", 1)
                if e_idx < 0:
                    if len(buf) > 1024:
                        buf.clear()
                    break
                inner_s = buf.rfind(b"\x81", 1, e_idx)
                if inner_s > 0:
                    del buf[:inner_s]
                    continue
                wire = bytes(buf[:e_idx + 1])
                del buf[:e_idx + 1]
                self.handle_rx_frame(wire)

    def run(self):
        period = 1.0 / max(0.2, self.args.rate)
        seq = 0
        while True:
            s = None
            try:
                s = socket.create_connection((self.args.host, self.args.port), timeout=5.0)
                s.settimeout(None)
                s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self.sock = s
                self.log("connected to %s:%d (proto=%s)" % (self.args.host, self.args.port, self.args.proto))
                t_rx = threading.Thread(target=self.rx_loop, args=(s,), daemon=True)
                t_rx.start()
                tow = 0
                last_t, rest_cm = time.monotonic(), 0.0
                while t_rx.is_alive():
                    lat, lon, cur_hdg, cur_spd = self.current_state()
                    gm = time.gmtime()
                    now_t = time.monotonic()
                    rest_cm += cur_spd * (now_t - last_t) * 100.0
                    last_t = now_t
                    moved_cm = int(rest_cm)
                    rest_cm -= moved_cm
                    if self.args.proto in ("hippo", "both"):
                        p_utc = encode_utc_constel(gm)
                        p_fix = encode_gps_fix_ex(
                            lat, lon,
                            heading_deg=cur_hdg,
                            speed_mps=cur_spd,
                            height_m=self.args.height,
                            tow_ms=tow,
                        )
                        p_dr = encode_fix_with_raw_dr(
                            lat, lon,
                            heading_deg=cur_hdg,
                            speed_mps=cur_spd,
                            height_m=self.args.height,
                            tow_ms=tow,
                            moved_cm=moved_cm,
                        )
                        if not self.send_bytes(p_utc + p_fix + p_dr):
                            break
                    if self.args.proto in ("nmea", "both"):
                        if not self.send_bytes(encode_nmea_pair(
                                lat, lon, cur_hdg, cur_spd,
                                self.args.height, gm)):
                            break
                    if seq % 10 == 0:
                        self.log("TX fix #%d lat=%.6f lon=%.6f hdg=%.1f spd=%.1f" % (
                            seq, lat, lon, cur_hdg, cur_spd))
                    seq += 1
                    tow = (tow + int(period * 1000)) % 604800000
                    time.sleep(period)
            except OSError as e:
                time.sleep(0.5)
                if seq == 0:
                    pass
                else:
                    self.log("reconnecting (%s)" % e)
            finally:
                with self.tx_lock:
                    self.sock = None
                if s:
                    try:
                        s.close()
                    except OSError:
                        pass


def selftest():
    # Read the messages as CHIPPOParser and CPositionMgr::ParsingHippo do: unstuffed, offsets from the start byte 0x81.
    def msg(wire, code, sub, size):
        assert wire[0] == 0x81 and wire[-1] == 0x82
        assert (sum(wire) & 0xFF) == 0, "checksum failed"
        m = b"\x81" + unstuff_hippo(wire) + b"\x82"
        assert len(m) == size, f"{code:02x}-{sub:02x}: expected {size} bytes, got {len(m)}"
        assert m[1:3] == bytes((code, sub))
        return m

    def position(m, at, lat, lon):
        lat_i, lon_i, h, hdg, spd = struct.unpack_from("<iihHH", m, at)
        assert abs(lat_i * 180.0 / (1 << 31) - lat) < 1e-5, "latitude comes first"
        assert abs(lon_i * 180.0 / (1 << 31) - lon) < 1e-5
        assert spd == 3000, f"expected 3000 cm/s, got {spd}"
        assert abs(hdg * 180.0 / 32768.0 - 90.0) < 0.02
        assert h == 150

    for lat, lon in ((39.0, -95.0), (42.274686, -83.625311), (-33.9, 151.2)):
        kw = dict(heading_deg=90.0, speed_mps=30.0, height_m=150, tow_ms=123456)
        m = msg(encode_gps_fix_ex(lat, lon, **kw), 0x31, 0x02, 43)
        assert struct.unpack_from("<I", m, 3) == (123456,) and m[8] == 0x11
        position(m, 9, lat, lon)
        m = msg(encode_fix_with_raw_dr(lat, lon, moved_cm=600, **kw), 0x30, 0x02, 51)
        assert struct.unpack_from("<h", m, 26) == (600,), "distance since the last message, cm"
        assert m[3] == 0x15, "status0: bit 0 (map matching), 2 (fix) and 4 (GPS fix)"
        assert m[4] == 0x48, "status1: bits 3 and 6, not bit 1 (reverse gear)"
        assert struct.unpack_from("<I", m, 6) == (123456,)
        position(m, 10, lat, lon)

    t_ref = time.gmtime(1700000000)
    m = msg(encode_utc_constel(t_ref), 0x32, 0x01, 23)
    assert struct.unpack_from("<HBBBBB", m, 3) == tuple(t_ref[:6])

    ack = encode_ack_70(0x60)
    assert (sum(ack) & 0xFF) == 0 and unstuff_hippo(ack)[:4] == b"\x10\x01\x70\x60"

    print("gps_sim selftest OK")


def main():
    p = argparse.ArgumentParser(description="G80 GPS UART simulator (HIPPO / NMEA over TCP)")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=4564)
    p.add_argument("--log", default="")
    p.add_argument("--lat", type=float, default=42.274686)
    p.add_argument("--lon", type=float, default=-83.625311)
    p.add_argument("--heading", type=float, default=90.0)
    p.add_argument("--speed-mps", type=float, default=30.0)
    p.add_argument("--height", type=float, default=150.0)
    p.add_argument("--rate", type=float, default=1.0)
    p.add_argument("--proto", choices=["hippo", "nmea", "both"], default="hippo")
    p.add_argument("--route", choices=["none", "square", "spin"], default="none")
    p.add_argument("--spin-dps", type=float, default=6.0, help="--route spin: degrees per second")
    p.add_argument("--stationary", action="store_true")
    p.add_argument("--ctl", default="", help="live steering file: '<heading> <speed_mps> [<lat> <lon>]'")
    p.add_argument("--selftest", action="store_true")
    args = p.parse_args()
    if args.selftest:
        selftest()
        return
    GPSSim(args).run()


if __name__ == "__main__":
    main()
