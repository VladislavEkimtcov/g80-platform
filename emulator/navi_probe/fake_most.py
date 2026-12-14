#!/usr/bin/python
# Stand-in for DHAVN_MOSTManager's /navigation object (docs/43 4.1e): owns com.dhavn.mostmanager.qtdbus
# on the meego session bus, answers AppNavi's calls, and on request emits onSearchRoute the way
# CNavigationFblockControl::SearchRouteHandler does: QDBusVariant(SSearchRoute (yqyiis)).
# usage: fake_most.py serve            (blocks; writes /tmp/fake_most.log)
#        fake_most.py route <lat> <lon> [name] [target]   (asks the server to emit)
import sys, time
import dbus, dbus.service, dbus.mainloop.glib
import gobject
NAME = 'com.dhavn.mostmanager.qtdbus'
IFACE = 'local.CNavigationAdaptor'
LOG = open('/tmp/fake_most.log', 'a', 0)
def log(s): LOG.write('%.3f %s\n' % (time.time(), s))

class Nav(dbus.service.Object):
    @dbus.service.signal(IFACE, signature='v')
    def onSearchRoute(self, v): log('emit onSearchRoute %r' % (v,))
    @dbus.service.signal(IFACE, signature='v')
    def onShowMap(self, v): pass
    @dbus.service.signal(IFACE, signature='v')
    def onRegisterMyLocation(self, v): pass
    @dbus.service.signal(IFACE, signature='uuus')
    def onSearchPOI(self, a, b, c, d): pass
    @dbus.service.method(IFACE, in_signature='uuu', out_signature='b')
    def SetSearchRoute(self, optype, handle, success):
        log('AppNavi SetSearchRoute optype=%d handle=%d success=%d' % (optype, handle, success)); return True
    @dbus.service.method(IFACE, in_signature='uuu', out_signature='b')
    def SetShowMap(self, a, b, c): log('SetShowMap'); return True
    # test hook, not part of the real adaptor
    @dbus.service.method('g80emu.FakeMost', in_signature='iisy', out_signature='')
    def Route(self, lat, lon, name, target):
        s = dbus.Struct((dbus.Byte(6), dbus.UInt16(1), dbus.Byte(target), dbus.Int32(lat), dbus.Int32(lon),
                         dbus.String(name)), signature='yqyiis')
        self.onSearchRoute(dbus.Struct(s, signature='yqyiis', variant_level=1))

if sys.argv[1] == 'serve':
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    bn = dbus.service.BusName(NAME, bus)
    Nav(bus, '/navigation')
    log('serving %s' % NAME)
    gobject.MainLoop().run()
else:
    bus = dbus.SessionBus()
    o = bus.get_object(NAME, '/navigation')
    tgt = int(sys.argv[5]) if len(sys.argv) > 5 else 1
    o.Route(int(float(sys.argv[2]) * 1e7), int(float(sys.argv[3]) * 1e7), sys.argv[4] if len(sys.argv) > 4 else 'X',
            tgt, dbus_interface='g80emu.FakeMost')
    print 'sent'
