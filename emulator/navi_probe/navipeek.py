# guest, python 2.6, root: read AppNavi state the 0x115 encoder uses (docs/43 4.1d)
# AppNavi state reader for the SD-card build (md5 00dcaf13...): g_pMainFrm 0x84b2220, g_bRunningRP 0x84b331c.
# The firmware-unpacked build (cabe0cf7...) has them at 0x84b3560 / 0x84b465c. Needs root (ptrace).
import struct, sys, time, os
pid = int(os.popen('pidof AppNavi').read().split()[0])
import ctypes
libc = ctypes.CDLL('libc.so.6', use_errno=True)
libc.ptrace.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p]
f = open('/proc/%d/mem' % pid, 'rb')
def attach():
    if libc.ptrace(16, pid, None, None) != 0: raise OSError(ctypes.get_errno(), 'PTRACE_ATTACH')
    os.waitpid(pid, 0x40000000)  # __WALL
def detach(): libc.ptrace(17, pid, None, None)
def rd(a, n): f.seek(a); return f.read(n)
def u32(a): return struct.unpack('<I', rd(a, 4))[0]
attach()
var = 0x84b2220          # g_pMainFrm (.dynsym, SD-card build)
G = u32(var)
R = u32(G + 0x74); M = u32(G + 0x64)
n = int(sys.argv[1]) if len(sys.argv) > 1 else 1
detach()
for i in range(n):
    attach()
    hd = struct.unpack('<h', rd(G + 0xc8, 2))[0]
    rec = rd(R + 0x4540, 8)
    print '%.1f G+c8=%d(%.1fdeg) G+e7=%d G+141=%#x mode=%d runRP=%d units=%d rec=%s dist=%d' % (
        time.time() % 1000, hd, hd * 0.1, ord(rd(G + 0xe7, 1)), ord(rd(G + 0x141, 1)), ord(rd(R + 0x130, 1)) & 0x3f,
        ord(rd(0x84b331c, 1)), ord(rd(M + 0x1914, 1)), rec.encode('hex'), u32(R + 0xbec))
    detach()
    sys.stdout.flush()
    if i < n - 1: time.sleep(2)
