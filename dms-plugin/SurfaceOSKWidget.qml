import QtQuick
import Quickshell
import Quickshell.Io
import qs.Common
import qs.DCommon.Widgets
import qs.Modules.Plugins

PluginComponent {
    id: root

    property bool isActive: false
    readonly property string oskBin: Quickshell.env("HOME") + "/.local/bin/surface-osk"

    ccWidgetIcon: "keyboard"
    ccWidgetPrimaryText: "On-Screen Keyboard"
    ccWidgetSecondaryText: root.isActive ? "Visible" : "Hidden"
    ccWidgetIsActive: root.isActive
    onCcWidgetToggled: root.toggleOSK()

    function toggleOSK() {
        root.isActive = !root.isActive;
        Quickshell.execDetached([root.oskBin, "toggle"]);
        watchReconnect.interval = 400;
        watchReconnect.restart();
    }

    function ensureWatch() {
        if (!watchProc.running) {
            watchProc.running = true;
        }
    }

    pillClickAction: () => {
        root.toggleOSK();
    }

    pillRightClickAction: () => {
        root.toggleOSK();
    }

    Process {
        id: watchProc
        command: [root.oskBin, "watch"]
        running: true

        stdout: SplitParser {
            onRead: line => {
                const s = String(line).trim();
                if (s === "visible") {
                    root.isActive = true;
                } else if (s === "hidden") {
                    root.isActive = false;
                }
            }
        }

        onExited: (exitCode, exitStatus) => {
            root.isActive = false;
            watchReconnect.interval = 3500;
            watchReconnect.restart();
        }
    }

    Timer {
        id: watchReconnect
        interval: 3500
        repeat: false
        onTriggered: root.ensureWatch()
    }

    horizontalBarPill: Component {
        Row {
            spacing: 4

            DIcon {
                name: "keyboard"
                color: root.isActive ? Theme.primary : Theme.surfaceText
                size: root.iconSize
                anchors.verticalCenter: parent.verticalCenter
            }

            Rectangle {
                width: 5
                height: 5
                radius: 2.5
                color: Theme.primary
                visible: root.isActive
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }

    verticalBarPill: Component {
        Column {
            spacing: 2

            DIcon {
                name: "keyboard"
                color: root.isActive ? Theme.primary : Theme.surfaceText
                size: root.iconSize
                anchors.horizontalCenter: parent.horizontalCenter
            }

            Rectangle {
                width: 5
                height: 5
                radius: 2.5
                color: Theme.primary
                visible: root.isActive
                anchors.horizontalCenter: parent.horizontalCenter
            }
        }
    }
}
