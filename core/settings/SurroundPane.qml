// The right side of the car's own Sound > Premium Sound > Surround Sound: ways of playing stereo, each with a picture of who plays what.
// Takes the place of the factory's one text there (DHAVN_AppSettings_Sound_Surround.qml); the menu around it stays the factory's.
// Written for this project. The cabin picture is the unit's own (Balance screen), used in place, not shipped.
// QtQuick 1.1, Qt 4.8. The car's own switch does the first two; for the others the choice is kept in this app's own small database
// (table c, key "choice"), and core/sound/g80-sound, the player of the apps that take part, reads it there (spec 30 section 14).
import QtQuick 1.1
import com.settings.variables 1.0
import AppEngineQMLConstants 1.0

DHAVN_AppSettings_FocusedItem {
    id: pane
    name: "SurroundPane"
    y: 73
    anchors.left: parent.left
    anchors.leftMargin: 687
    width: 593
    height: 554
    default_x: -1           // no children to focus: wheel and push come here
    default_y: -1

    // fl/fr, c, rl/rr: how loud (0..1); late: the rear comes later
    property variant modes: [
        { id: "car", title: "Car Surround", fl: 0.8, c: 0.55, r: 0.6, late: true, car: true,
          text: "The car's own surround. Wide,\nwith an echo from behind." },
        { id: "all", title: "All Speakers", fl: 0.7, c: 0.35, r: 0.7, late: false, car: false,
          text: "Front and rear play\nthe same, together." },
        { id: "front", title: "Front Stage", fl: 1.0, c: 0, r: 0, late: false, car: false,
          text: "Plain stereo, only in front.\nCarPlay music only." },
        { id: "dry", title: "Light Room", fl: 0.9, c: 0.5, r: 0.25, late: false, car: false,
          text: "Voices in the center, little behind.\nCarPlay music only." },
        { id: "house", title: "Studio 5.1", fl: 0.8, c: 0.4, r: 0.6, late: false, car: false,
          text: "Mixed like a typical 5.1 album.\nCarPlay music only." }
    ]
    property int at: 1
    property variant m: modes[at]

    // The driver's choice. A unit without storage shows the menu all the same and forgets the last three.
    function db(work) {
        try { openDatabaseSync("g80sound", "", "G80 sound", 1000).transaction(work) } catch (e) { EngineListener.printLogMessage("SurroundPane: " + e) }
    }
    function keep() {               // the car's own is not kept: its switch says it, and off means back to the last of the others
        if (modes[at].car) return
        db(function(t) {
            t.executeSql("CREATE TABLE IF NOT EXISTS c(k TEXT PRIMARY KEY, v TEXT)")
            t.executeSql("INSERT OR REPLACE INTO c VALUES('choice', ?)", [pane.modes[pane.at].id])
        })
    }
    function kept() {
        var at = 1
        db(function(t) {
            t.executeSql("CREATE TABLE IF NOT EXISTS c(k TEXT PRIMARY KEY, v TEXT)")
            var r = t.executeSql("SELECT v FROM c WHERE k='choice'")
            for (var i = 1; r.rows.length && i < pane.modes.length; i++) if (pane.modes[i].id == r.rows.item(0).v) at = i
        })
        return at
    }
    function follow() { at = SettingsStorage.surround ? 0 : last }      // the car's switch comes first: on = Car Surround, whatever was kept
    Component.onCompleted: { last = kept(); follow() }

    function turn(d) {
        at = (at + d + modes.length) % modes.length
        apply.restart()
    }
    property int last: 1            // the last of the others
    onAtChanged: if (!modes[at].car) last = at
    // a push, to compare: Car Surround and the last of the others. Not on the release: that may belong to the push that opened the screen.
    onJogSelected: if (status == UIListenerEnum.KEY_STATUS_PRESSED) { at = modes[at].car ? last : 0; apply.restart() }
    onJogWheelRight: turn(1)
    onJogWheelLeft: turn(-1)

    // what the factory's own on/off line does, and only when it changes something
    Timer {
        id: apply
        interval: 400
        onTriggered: {
            pane.keep()
            if (pane.modes[pane.at].car == SettingsStorage.surround) return
            SettingsStorage.surround = pane.modes[pane.at].car
            SettingsStorage.SaveSetting(SettingsStorage.surround, Settings.DB_KEY_SOUND_SURROUND)
            EngineListener.NotifyApplication(Settings.DB_KEY_SOUND_SURROUND, SettingsStorage.surround, "", UIListener.getCurrentScreen())
        }
    }
    // The factory's line opens this screen and switches at the same moment. Looking must not change anything: that one switch is taken back,
    // before the factory's timer (0.3 s) saves it. From then on the line switches between Car Surround and the last of the others.
    property bool wide: isFourDepthMenuScreenOn
    property bool opening: false
    onWideChanged: if (wide) { opening = true; opened.restart() }
    Timer { id: opened; interval: 50; onTriggered: pane.opening = false }
    Connections {           // the line on the left, a reset, or another program changed it
        target: SettingsStorage
        onSurroundChanged: {
            if (pane.opening) { pane.opening = false; SettingsStorage.surround = !SettingsStorage.surround }
            else if (!apply.running && pane.modes[pane.at].car != SettingsStorage.surround) pane.follow()
        }
    }

    Text {
        id: title
        anchors.horizontalCenter: parent.horizontalCenter
        y: 2
        text: pane.m.title
        color: pane.focus_visible ? "#7cbdff" : "#fafafa"
        font.family: EngineListener.getFont(true)
        font.pixelSize: 44
    }

    Item {
        id: cabin
        width: 472; height: 469
        scale: 0.66
        transformOrigin: Item.Top
        anchors.horizontalCenter: parent.horizontalCenter
        y: 84
        Image { source: "/app/share/images/AppSettings/settings/bg_sound_seat.png" }
        Repeater {
            model: 5        // front left, center, front right, rear left, rear right
            Item {
                id: sp
                property real level: index == 1 ? pane.m.c : index < 3 ? pane.m.fl : pane.m.r
                property bool rear: index > 2
                property color tint: rear && pane.m.late ? "#ffb347" : "#4db2ff"
                x: [84, 236, 388, 84, 388][index]
                y: rear ? 392 : (index == 1 ? 40 : 62)
                Repeater {  // sound: rings whose size is how loud
                    model: 3
                    Rectangle {
                        property real d: 34 + (index + 1) * 46 * sp.level
                        width: d; height: d; radius: d / 2
                        x: -d / 2; y: -d / 2
                        color: "transparent"
                        border.width: 4
                        border.color: sp.tint
                        smooth: true
                        opacity: sp.level > 0 ? 0.75 - index * 0.22 : 0
                        Behavior on width { NumberAnimation { duration: 250 } }
                        Behavior on opacity { NumberAnimation { duration: 250 } }
                    }
                }
                Rectangle {
                    width: 30; height: 30; radius: 15; x: -15; y: -15
                    smooth: true
                    color: sp.level > 0 ? sp.tint : "#404850"
                    border.width: 2; border.color: "#c8d4e0"
                }
            }
        }
    }

    Text {
        anchors.horizontalCenter: parent.horizontalCenter
        y: 418
        width: 570
        horizontalAlignment: Text.AlignHCenter
        text: pane.m.text
        color: "#c1c1c1"
        font.family: EngineListener.getFont(false)
        font.pixelSize: 32
    }

    Row {
        anchors.horizontalCenter: parent.horizontalCenter
        y: 516
        spacing: 16
        Repeater {
            model: pane.modes.length
            Rectangle { width: 14; height: 14; radius: 7; smooth: true; color: index == pane.at ? "#4db2ff" : "#505860" }
        }
    }

    MouseArea {             // left half: the one before, right half: the next
        anchors.fill: parent
        onClicked: pane.turn(mouseX < width / 2 ? -1 : 1)
    }
}
