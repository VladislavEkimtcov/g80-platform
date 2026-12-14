#!/usr/bin/env python3
"""Feed live video into the emulated head unit's iBox display input (SHIMS.md R10).

On the car the iBox (telematics unit) sends its 1280x720 screen to the head unit, which shows
it in AppIBox (Home > Blue Link > Apps). The emulator has no iBox; `g80emu run --ibox` attaches
a raw disk instead and the guest's /dev/video/ibox stand-in shows whatever frames are in it.
This tool writes those frames.

Sources:
  android  Android Auto from the Android phone plugged into this Mac: a real Android Auto session
           (androidauto/tools/aa_session.py) whose video goes to the screen, whose sound plays on
           this Mac, and which gets the touches made on the car panel's screen mirror
           (`g80emu web`). Waits for the phone, and for the next one after it is unplugged.
  iphone   the screen of the iPhone plugged into this Mac (QuickTime USB screen mirroring,
           carplay/tools/qvh). This is the phone's own screen, NOT CarPlay: CarPlay needs an
           accessory that passes Apple's authentication, which nothing in this repo does.
  file     any video file ffmpeg can read (looped)
  test     ffmpeg test pattern

Disk layout (read by emulator/shim/v4l2_ibox/v4l2_ibox.c): 4096-byte header
{ "G80IBOXF", u32 seq, u32 x, u32 y, u32 w, u32 h } then w*h BGRX pixels at offset 4096.
seq is odd while a frame is being written.
"""
import argparse
import os
import select
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
QVH = os.path.join(HERE, "..", "carplay", "tools", "qvh")
AA_SESSION = os.path.join(HERE, "..", "androidauto", "tools", "aa_session.py")
SCREEN_W, SCREEN_H = 1280, 720
HDR = 4096


def log(msg):
    print(time.strftime("%H:%M:%S"), msg, flush=True)


class Feed:
    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR)
        self.seq = int(time.time()) & 0x3FFFFFFE or 2   # even, and new after a restart

    def write(self, x, y, w, h, pixels):
        pad = (-len(pixels)) % HDR
        self.seq += 1
        os.pwrite(self.fd, struct.pack("<8s5I", b"G80IBOXF", self.seq, x, y, w, h).ljust(HDR, b"\0"), 0)
        os.pwrite(self.fd, pixels + b"\0" * pad, HDR)
        self.seq += 1
        os.pwrite(self.fd, struct.pack("<8s5I", b"G80IBOXF", self.seq, x, y, w, h).ljust(HDR, b"\0"), 0)


def fit(src_w, src_h, top=0):
    """Largest even-sized box with the source's aspect ratio inside the screen below `top`."""
    if src_w <= 0 or src_h <= 0:
        return SCREEN_W, SCREEN_H - top, 0, top
    s = min(SCREEN_W / src_w, (SCREEN_H - top) / src_h)
    w, h = int(src_w * s) & ~1, int(src_h * s) & ~1
    return w, h, (SCREEN_W - w) // 2, top + (SCREEN_H - top - h) // 2


def relay_h264(fifo, ff):
    """Copy the capture's H.264 from its FIFO to ffmpeg, and close each picture when the stream
    goes quiet. A phone sends a picture only when its screen changes, and a decoder cannot know a
    picture is complete until the next one starts; an access unit delimiter tells it."""
    AUD = b"\x00\x00\x00\x01\x09\xf0"
    fd = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
    dirty = False
    dump = open(os.environ["G80_FEED_DUMP"], "wb") if os.environ.get("G80_FEED_DUMP") else None
    try:
        while ff.poll() is None:
            ready, _, _ = select.select([fd], [], [], 0.25)
            data = b""
            if ready:
                try:
                    data = os.read(fd, 1 << 16)
                except BlockingIOError:
                    data = b""
                if not data:            # no writer (yet, or any more)
                    time.sleep(0.1)
            if data:
                if dump:
                    dump.write(data)
                    dump.flush()
                ff.stdin.write(data)
                dirty = True
            elif dirty:
                ff.stdin.write(AUD)
                dirty = False
            ff.stdin.flush()
    except (BrokenPipeError, OSError):
        pass
    finally:
        os.close(fd)


def pump(feed, ffmpeg_in, w, h, x, y, fps, extra_in=(), producer=None, start_timeout=0, nobuffer=True):
    """Run ffmpeg on one input, write its frames to the feed until it ends. Returns frame count."""
    relay = producer is not None
    # nobuffer: with a Pixel 3's Android Auto stream (parameter sets sent twice before the first
    # picture) ffmpeg 7 then outputs no frame at all, so that source turns it off.
    cmd = ["ffmpeg", "-loglevel", "error", *(("-fflags", "nobuffer") if nobuffer else ()), "-flags", "low_delay",
           "-probesize", "4096" if relay else "200000", "-analyzeduration", "0", *extra_in,
           "-i", "pipe:0" if relay else ffmpeg_in,
           "-vf", f"scale={w}:{h}", "-fps_mode", "passthrough", "-pix_fmt", "bgr0", "-f", "rawvideo", "-"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stdin=subprocess.PIPE if relay else subprocess.DEVNULL)
    if relay:
        threading.Thread(target=relay_h264, args=(ffmpeg_in, p), daemon=True).start()
    out = p.stdout
    assert out is not None
    size, n, last = w * h * 4, 0, 0.0
    state = {"n": 0}

    def watchdog():
        # ffmpeg blocks for ever on a FIFO whose writer died or never produced anything.
        t0 = time.monotonic()
        while p.poll() is None:
            time.sleep(1)
            dead = producer is not None and producer.poll() is not None
            late = start_timeout and state["n"] == 0 and time.monotonic() - t0 > start_timeout
            if dead or late:
                log("no video from the source" if late else "the capture process ended")
                p.kill()
                return
    threading.Thread(target=watchdog, daemon=True).start()
    try:
        while True:
            buf = out.read(size)
            if len(buf) < size:
                break
            # Frames arrive in real time (a phone sends one only when its screen changes), so
            # limit the rate by the wall clock; raw H.264 has no usable timestamps.
            now = time.monotonic()
            if now - last < 1.0 / fps:
                continue
            last = now
            feed.write(x, y, w, h, buf)
            n += 1
            state["n"] = n
            if n == 1:
                log(f"first frame written ({w}x{h} at {x},{y})")
    finally:
        p.kill()
        p.wait()
    return n


def run_iphone(feed, args):
    src_w, src_h = (int(v) for v in args.phone_size.split("x"))
    w, h, x, y = fit(src_w, src_h, args.top)
    while True:
        tmp = tempfile.mkdtemp(prefix="iboxfeed.")
        # qvh also records the phone's sound; it is not used, and the file would grow without limit
        fifo, wav = os.path.join(tmp, "v.h264"), "/dev/null"
        os.mkfifo(fifo)
        q = subprocess.Popen([QVH, "record", fifo, wav], stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
        log("qvh started, waiting for the iPhone's video")
        try:
            n = pump(feed, fifo, w, h, x, y, args.fps, ("-framerate", "30", "-f", "h264"),
                     producer=q, start_timeout=25)
            log(f"stream ended after {n} frames")
        finally:
            q.send_signal(signal.SIGINT)
            try:
                q.wait(timeout=5)
            except subprocess.TimeoutExpired:
                q.kill()
            os.remove(fifo)
            os.rmdir(tmp)
        # Phone unplugged, or still re-enumerating: after a capture ends the Mac needs several
        # seconds before it lists the phone again, and qvh fails at once until then.
        time.sleep(8)


def card(feed, lines):
    """Show a text card on the screen (between sessions)."""
    try:
        from PIL import Image, ImageDraw, ImageFont
    except ImportError:
        feed.write(0, 0, 64, 64, bytes(64 * 64 * 4))       # the rest of the screen is black
        return
    img = Image.new("RGBX", (SCREEN_W, SCREEN_H), (16, 18, 22))
    d = ImageDraw.Draw(img)
    y = 300
    for i, text in enumerate(lines):
        try:
            font = ImageFont.truetype("/System/Library/Fonts/Helvetica.ttc", 44 if i == 0 else 28)
        except OSError:
            font = ImageFont.load_default()
        d.text((SCREEN_W // 2, y), text, font=font, anchor="mm", fill=(235, 235, 235) if i == 0 else (150, 160, 170))
        y += 70 if i == 0 else 44
    r, g, b, x = img.split()
    feed.write(0, 0, SCREEN_W, SCREEN_H, Image.merge("RGBX", (b, g, r, x)).tobytes())


def run_android(feed, args):
    w, h, x, y = fit(1280, 720, args.top)
    fps = args.fps or 15
    while True:
        card(feed, ["Android Auto", "Plug an Android phone into the Mac and unlock it"])
        tmp = tempfile.mkdtemp(prefix="iboxfeed.")
        fifo = os.path.join(tmp, "v.h264")
        os.mkfifo(fifo)
        cmd = [sys.executable, AA_SESSION, "--video-out", fifo, "--touch-port", str(args.touch_port),
               "--touch-rect", f"{x},{y},{w},{h}", "--feed-disk", args.disk, "--dpi", str(args.dpi)]
        if args.tcp:
            cmd += ["--tcp", args.tcp]
        if not args.no_audio:
            cmd.append("--audio")
        s = subprocess.Popen(cmd, stdin=subprocess.DEVNULL)
        try:
            n = pump(feed, fifo, w, h, x, y, fps, ("-framerate", "30", "-f", "h264"), producer=s, nobuffer=False)
            log(f"stream ended after {n} frames")
        finally:
            if s.poll() is None:
                s.terminate()
            try:
                code = s.wait(timeout=8)
            except subprocess.TimeoutExpired:
                s.kill()
                code = s.wait()
            os.remove(fifo)
            os.rmdir(tmp)
        if code == 2:
            card(feed, ["Android Auto", "The phone did not answer: unplug it and plug it in again"])
            time.sleep(10)
        elif args.tcp:
            return
        else:
            time.sleep(3)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", choices=["android", "iphone", "file", "test"])
    ap.add_argument("path", nargs="?", help="video file for 'file'")
    ap.add_argument("--disk", default=os.path.join(
        os.environ.get("G80_EMU_DIR", os.path.expanduser("~/Downloads/NaU/g80_emu")), "run", "iboxfb.img"))
    ap.add_argument("--run-dir", help="runtime directory of the emulator instance")
    ap.add_argument("--fps", type=int, default=0,
                    help="frames per second written to the guest (default 15 for android, else 8)")
    ap.add_argument("--touch-port", type=int, default=5277, help="android: UDP port the car panel sends touches to")
    ap.add_argument("--dpi", type=int, default=140, help="android: screen density told to the phone")
    ap.add_argument("--no-audio", action="store_true", help="android: do not play the phone's sound on this Mac")
    ap.add_argument("--tcp", help="android: host:port of aa_mock_phone.py instead of a phone on USB")
    ap.add_argument("--phone-size", default="1082x2340", help="the iPhone stream's size (qvh reports it)")
    ap.add_argument("--size", default="1280x720", help="source size for 'file' (for the aspect ratio)")
    ap.add_argument("--top", type=int, default=93,
                    help="keep the picture below this row: the head unit draws its status bar "
                         "(home button, clock) over the top 93 rows of the iBox screen")
    args = ap.parse_args()
    if not os.path.exists(args.disk):
        sys.exit(f"{args.disk} not found: start the VM with `g80emu run <name> --ibox`")
    feed = Feed(args.disk)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(0))   # so `finally` stops the child processes
    if args.source == "android":
        run_android(feed, args)
        return
    args.fps = args.fps or 8
    if args.source == "iphone":
        run_iphone(feed, args)
    elif args.source == "test":
        pump(feed, f"testsrc=size={SCREEN_W}x{SCREEN_H}:rate=25", SCREEN_W, SCREEN_H, 0, 0, args.fps,
             ("-re", "-f", "lavfi"))
    else:
        if not args.path:
            sys.exit("file: give a path")
        sw, sh = (int(v) for v in args.size.split("x"))
        w, h, x, y = fit(sw, sh, args.top)
        while pump(feed, args.path, w, h, x, y, args.fps, ("-re",)):
            pass


if __name__ == "__main__":
    main()
