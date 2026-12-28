import QtQuick
import Quickshell
import qs.Common
import qs.DCommon.Widgets
import qs.Modules.Plugins

PluginSettings {
    id: root
    pluginId: "surfaceOSK"

    property bool ready: false
    readonly property string oskBin: Quickshell.env("HOME") + "/.local/bin/surface-osk"

    Component.onCompleted: Qt.callLater(() => { root.ready = true; })

    function applyArg(arg) {
        if (!root.ready) return;
        Quickshell.execDetached([root.oskBin, arg]);
    }

    StyledText {
        width: parent.width
        text: "Surface OSK"
        font.pixelSize: Theme.fontSizeLarge
        font.weight: Theme.fontWeightMedium
        color: Theme.surfaceText
    }

    StyledText {
        width: parent.width
        text: "On-screen keyboard with an embedded multi-touch Precision Touchpad for detachable Linux tablets and 2-in-1 devices."
        font.pixelSize: Theme.fontSizeSmall
        color: Theme.surfaceVariantText
        wrapMode: Text.WordWrap
    }

    ToggleSetting {
        settingKey: "fourFingerTap"
        label: "4-Finger Screen Tap Toggle"
        description: "Tap anywhere on the touchscreen with 4 fingers to show or hide the keyboard (requires 'input' group membership)"
        defaultValue: true
        onValueChanged: root.applyArg(value ? "4tap:on" : "4tap:off")
    }

    SelectionSetting {
        settingKey: "touchpadMode"
        label: "Center Touchpad Mode"
        description: "Choose how touches inside the center key overlay behave"
        options: [
            { label: "Auto (Tap = Key, Slide / Multi-finger = Touchpad)", value: "auto" },
            { label: "Pad Only (Always Touchpad)", value: "pad" },
            { label: "Keys Only (Touchpad Disabled)", value: "keys" }
        ]
        defaultValue: "auto"
        onValueChanged: root.applyArg("mode:" + value)
    }

    SelectionSetting {
        settingKey: "keyboardSize"
        label: "Keyboard Height"
        description: "Choose the height preset for the on-screen keyboard"
        options: [
            { label: "Compact (S)", value: "s" },
            { label: "Standard (M)", value: "m" },
            { label: "Tall (L)", value: "l" }
        ]
        defaultValue: "m"
        onValueChanged: root.applyArg("size:" + value)
    }

    SliderSetting {
        settingKey: "panelOpacity"
        label: "Keyboard Opacity"
        description: "Adjust panel transparency so content underneath remains visible"
        defaultValue: 46
        minimum: 20
        maximum: 98
        unit: "%"
        onValueChanged: root.applyArg("opacity:" + Math.round(value))
    }

    SliderSetting {
        settingKey: "touchpadSensitivity"
        label: "Pointer Sensitivity"
        description: "Adjust pointer speed multiplier (10 = 1.0x, 19 = 1.9x, 50 = 5.0x)"
        defaultValue: 19
        minimum: 8
        maximum: 50
        unit: ""
        onValueChanged: root.applyArg("sens:" + (Math.round(value) / 10.0).toFixed(1))
    }

    SelectionSetting {
        settingKey: "secondaryLayout"
        label: "Secondary Key Legends"
        description: "Show Arabic dual legends alongside US English keys"
        options: [
            { label: "Auto-detect from compositor", value: "auto" },
            { label: "Always Show Arabic", value: "ara" },
            { label: "English Only", value: "off" }
        ]
        defaultValue: "auto"
        onValueChanged: root.applyArg("secondary:" + value)
    }
}
