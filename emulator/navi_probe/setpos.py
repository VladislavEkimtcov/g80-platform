# guest python 2.6: write a start position into AppNavi's ConfigMap.dat (1/360000 deg, CRC16-XMODEM)
import struct, sys
p = '/rw_data/data/AppNavi/UserData/NA/ConfigMap.dat'
d = bytearray(open(p, 'rb').read())
lat, lon = float(sys.argv[1]), float(sys.argv[2])
d[20:28] = struct.pack('<ii', int(round(lon * 360000)), int(round(lat * 360000)))
c = 0
for b in d[:160]:
    c ^= b << 8
    for _ in range(8): c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
d[163:165] = struct.pack('<H', c)
open(p, 'wb').write(str(d)); print 'pos set', struct.unpack('<ii', str(d[20:28])), hex(c)
