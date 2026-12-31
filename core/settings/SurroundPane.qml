// The right side of the car's own Sound > Premium Sound > Surround Sound: ways of playing stereo, each with a picture of who plays what.
// Takes the place of the factory's one text there (DHAVN_AppSettings_Sound_Surround.qml); the menu around it stays the factory's.
// Written for this project. The cabin picture is the unit's own (Balance screen), used in place, not shipped.
// QtQuick 1.1, Qt 4.7. PROTOTYPE: entries with engine != "" only show; the sound helper behind them is not built.
import QtQuick 1.1
import com.settings.variables 1.0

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
        { title: "Car Surround", fl: 0.8, c: 0.55, r: 0.6, late: true, car: true, engine: "",
          text: "The car's own surround. Wide,\nwith an echo from behind." },
        { title: "All Speakers", fl: 0.7, c: 0.35, r: 0.7, late: false, car: false, engine: "",
          text: "Front and rear play\nthe same, together." },
        { title: "Front Stage", fl: 1.0, c: 0, r: 0, late: false, car: false, engine: "front",
          text: "Plain stereo, only in front.\nCarPlay and card music only." },
        { title: "Light Room", fl: 0.9, c: 0.5, r: 0.25, late: false, car: false, engine: "dry",
          text: "Voices in the center, little behind.\nCarPlay and card music only." },
        { title: "Studio 5.1", fl: 0.8, c: 0.4, r: 0.6, late: false, car: false, engine: "house",
          text: "Mixed like a typical 5.1 album.\nCarPlay and card music only." }
    ]
    property int at: SettingsStorage.surround ? 0 : 1
    property variant m: modes[at]

    function turn(d) {
        at = (at + d + modes.length) % modes.length
        apply.restart()
    }
    onJogWheelRight: turn(1)
    onJogWheelLeft: turn(-1)

    // what the factory's own on/off line does, and only when it changes something
    Timer {
        id: apply
        interval: 400
        onTriggered: {
            if (pane.modes[pane.at].car == SettingsStorage.surround) return
            SettingsStorage.surround = pane.modes[pane.at].car
            SettingsStorage.SaveSetting(SettingsStorage.surround, Settings.DB_KEY_SOUND_SURROUND)
            EngineListener.NotifyApplication(Settings.DB_KEY_SOUND_SURROUND, SettingsStorage.surround, "", UIListener.getCurrentScreen())
        }
    }
    Connections {           // the line on the left, a reset, or another program changed it
        target: SettingsStorage
        onSurroundChanged: if (!apply.running && pane.modes[pane.at].car != SettingsStorage.surround) pane.at = SettingsStorage.surround ? 0 : 1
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
