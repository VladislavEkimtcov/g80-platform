# guest, python 2.6, root: dump libiEngine2.so's g_rg_option (SD build: .data 0x60aee0, 0x37c bytes)
import os, struct, ctypes, sys
pid = int(os.popen('pidof AppNavi').read().split()[0])
base = None
for l in open('/proc/%d/maps' % pid):
    if 'libiEngine2.so' in l and l.split()[2] == '00000000':
        base = int(l.split('-')[0], 16); break
libc = ctypes.CDLL('libc.so.6', use_errno=True)
libc.ptrace.argtypes = [ctypes.c_long, ctypes.c_long, ctypes.c_void_p, ctypes.c_void_p]
if libc.ptrace(16, pid, None, None) != 0: raise OSError(ctypes.get_errno(), 'attach')
os.waitpid(pid, 0x40000000)
f = open('/proc/%d/mem' % pid, 'rb'); f.seek(base + 0x60aee0); b = f.read(0x37c)
libc.ptrace(17, pid, None, None)
print 'base %#x' % base
for i in range(0, 0x37c, 16):
    print '%03x %s' % (i, ' '.join('%08x' % x for x in struct.unpack_from('<%dI' % (min(16, 0x37c - i) // 4), b, i)))
