import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Window

ApplicationWindow {
    id: win
    width: 1100
    height: 740
    minimumWidth: 1040
    minimumHeight: 520
    visible: true
    title: "Shaderpaper"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property var passNames: ["Image", "Common", "Buffer A", "Buffer B", "Buffer C", "Buffer D"]
    readonly property color line: theme.colors.selection || theme.foreground
    // The theme's own muted colour is too faint to read in some themes.
    readonly property color muted: Qt.alpha(theme.foreground, 0.7)

    function apply() {
        backend.apply(Math.round(Screen.width * Screen.devicePixelRatio), Math.round(Screen.height * Screen.devicePixelRatio))
    }

    onClosing: backend.save()

    Shortcut { sequence: "F1"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: win.close() }
    Shortcut { sequence: "Ctrl+W"; onActivated: win.close() }
    Shortcut { sequence: "Ctrl+Return"; onActivated: win.apply() }
    Shortcut { sequence: "Ctrl+N"; onActivated: backend.create() }
    Shortcut { sequence: "Ctrl+."; onActivated: backend.stop() }
    Shortcut { sequence: "Ctrl+Tab"; onActivated: tabs.currentIndex = (tabs.currentIndex + 1) % win.passNames.length }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            anchors.fill: parent
            spacing: 0

            // The library.
            Rectangle {
                Layout.preferredWidth: 220
                Layout.fillHeight: true
                color: theme.colors.lighter_background || theme.background

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 8

                    ListView {
                        id: list
                        objectName: "library"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 2
                        model: backend.library
                        delegate: Rectangle {
                            id: row
                            required property string modelData
                            width: ListView.view.width
                            height: 40
                            radius: Math.min(4, theme.radius)
                            color: modelData === backend.name ? win.line : "transparent"
                            Label {
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 12
                                verticalAlignment: Text.AlignVCenter
                                text: row.modelData
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: backend.open(row.modelData)
                            }
                        }
                    }
                    Button {
                        Layout.fillWidth: true
                        text: qsTr("New shader")
                        flat: true
                        Material.roundedScale: theme.radius
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.create()
                    }
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.margins: 16
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    TextField {
                        id: nameField
                        objectName: "nameField"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Name")
                        maximumLength: 80
                        Component.onCompleted: text = backend.name
                        onEditingFinished: backend.rename(text)
                        Connections {
                            target: backend
                            function onLoaded() { nameField.text = backend.name }
                        }
                    }
                    Button {
                        text: qsTr("Move to trash")
                        flat: true
                        Material.roundedScale: theme.radius
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.remove()
                    }
                }

                TabBar {
                    id: tabs
                    objectName: "tabs"
                    Layout.fillWidth: true
                    background: Item {}
                    Repeater {
                        model: win.passNames
                        delegate: TabButton {
                            required property string modelData
                            // These are Shadertoy's own names for its tabs. A
                            // dot marks the ones with code in them.
                            text: modelData + ((backend.passes[modelData] || "").trim() !== "" ? " •" : "")
                            font.capitalization: Font.MixedCase
                            focusPolicy: Qt.NoFocus
                        }
                    }
                }

                // One editor per pass, so each keeps its own undo history.
                StackLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    currentIndex: tabs.currentIndex
                    Repeater {
                        model: win.passNames
                        delegate: Rectangle {
                            id: page
                            required property string modelData
                            color: "transparent"
                            border.color: editor.activeFocus ? theme.accent : win.line
                            radius: theme.radius
                            ScrollView {
                                anchors.fill: parent
                                anchors.margins: 1
                                clip: true
                                // Code reads left to right in every language.
                                LayoutMirroring.enabled: false
                                LayoutMirroring.childrenInherit: true
                                TextArea {
                                    id: editor
                                    objectName: "editor " + page.modelData
                                    font.family: Qt.platform.os === "windows" ? "Consolas" : "monospace"
                                    font.pixelSize: 13
                                    textFormat: TextEdit.PlainText
                                    wrapMode: TextEdit.NoWrap
                                    selectByMouse: true
                                    tabStopDistance: 28
                                    padding: 12
                                    topPadding: 12
                                    background: Item {}
                                    Component.onCompleted: text = backend.passes[page.modelData] || ""
                                    onTextChanged: backend.setPass(page.modelData, text)
                                    Connections {
                                        target: backend
                                        function onLoaded() {
                                            const code = backend.passes[page.modelData] || ""
                                            if (editor.text !== code)
                                                editor.text = code
                                        }
                                    }
                                }
                            }
                            // Not placeholderText, which Material floats over
                            // the first line of code.
                            Label {
                                x: 13
                                y: 13
                                visible: editor.length === 0
                                text: page.modelData === "Image" ? qsTr("Paste the code from shadertoy.com here")
                                                                 : qsTr("Leave this empty unless the shader has this tab")
                                color: win.muted
                            }
                        }
                    }
                }

                RowLayout {
                    id: inputs
                    readonly property string pass: win.passNames[tabs.currentIndex]
                    readonly property var values: ["auto", "none", "A", "B", "C", "D", "noise", "grey"]
                    Layout.fillWidth: true
                    // Common is shared text and reads nothing itself.
                    visible: pass !== "Common"
                    spacing: 8
                    Repeater {
                        model: 4
                        delegate: ColumnLayout {
                            id: input
                            required property int index
                            Layout.fillWidth: true
                            Layout.preferredWidth: 1
                            spacing: 2
                            Label {
                                text: "iChannel" + input.index
                                font.pixelSize: 12
                                color: win.muted
                            }
                            ComboBox {
                                objectName: "channel" + input.index
                                Layout.fillWidth: true
                                focusPolicy: Qt.NoFocus
                                Material.roundedScale: theme.radius
                                model: [qsTr("Auto"), qsTr("Nothing"), "Buffer A", "Buffer B", "Buffer C", "Buffer D",
                                        qsTr("Colour noise"), qsTr("Grey noise")]
                                readonly property var chosen: backend.channels[inputs.pass]
                                currentIndex: Math.max(0, inputs.values.indexOf(chosen ? chosen[input.index] : "auto"))
                                onActivated: at => {
                                    backend.setChannel(inputs.pass, input.index, inputs.values[at])
                                    // Picking an item breaks the binding.
                                    currentIndex = Qt.binding(() => Math.max(0, inputs.values.indexOf(chosen ? chosen[input.index] : "auto")))
                                }
                            }
                        }
                    }
                }

                Label {
                    objectName: "status"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    maximumLineCount: 6
                    elide: Text.ElideRight
                    color: backend.error !== "" ? (theme.colors.red || "#ff6b6b") : theme.foreground
                    text: {
                        if (backend.busy)
                            return qsTr("Trying the shader…")
                        if (backend.error !== "")
                            return backend.error
                        if (backend.load > 1)
                            return qsTr("Running, but too heavy to reach this frame rate. Lower the resolution.")
                        if (backend.load >= 0)
                            return qsTr("Running. It keeps the GPU busy about %1% of the time.").arg(Math.max(1, Math.round(backend.load * 100)).toLocaleString(Qt.locale(translator.language), 'f', 0))
                        return backend.running ? qsTr("The live wallpaper is on") : qsTr("The live wallpaper is off")
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8
                    ComboBox {
                        id: fpsBox
                        objectName: "fps"
                        readonly property var values: [15, 24, 30, 60]
                        Layout.preferredWidth: 120
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        model: values.map(v => qsTr("%1 fps").arg(v.toLocaleString(Qt.locale(translator.language), 'f', 0)))
                        currentIndex: Math.max(0, values.indexOf(backend.fps))
                        onActivated: at => {
                            backend.fps = values[at]
                            currentIndex = Qt.binding(() => Math.max(0, values.indexOf(backend.fps)))
                        }
                    }
                    ComboBox {
                        id: scaleBox
                        objectName: "scale"
                        readonly property var values: [1, 0.75, 0.5, 0.25]
                        Layout.preferredWidth: 180
                        focusPolicy: Qt.NoFocus
                        Material.roundedScale: theme.radius
                        model: values.map(v => qsTr("%1% resolution").arg((v * 100).toLocaleString(Qt.locale(translator.language), 'f', 0)))
                        currentIndex: Math.max(0, values.indexOf(backend.scale))
                        onActivated: at => {
                            backend.scale = values[at]
                            currentIndex = Qt.binding(() => Math.max(0, values.indexOf(backend.scale)))
                        }
                    }
                    Switch {
                        id: loginSwitch
                        objectName: "atLogin"
                        text: qsTr("Start at login")
                        focusPolicy: Qt.NoFocus
                        checked: backend.atLogin
                        onToggled: {
                            backend.atLogin = checked
                            checked = Qt.binding(() => backend.atLogin)
                        }
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        objectName: "stop"
                        text: qsTr("Stop")
                        flat: true
                        enabled: backend.running
                        Material.roundedScale: theme.radius
                        focusPolicy: Qt.NoFocus
                        onClicked: backend.stop()
                    }
                    Button {
                        id: applyButton
                        objectName: "apply"
                        text: qsTr("Set as wallpaper")
                        highlighted: true
                        enabled: !backend.busy
                        Material.roundedScale: theme.radius
                        focusPolicy: Qt.NoFocus
                        onClicked: win.apply()
                        contentItem: Label {
                            text: applyButton.text
                            font: applyButton.font
                            color: theme.accentForeground
                            opacity: applyButton.enabled ? 1 : 0.5
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: win.line
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            Repeater {
                model: [
                    { keys: "Ctrl+Enter", action: qsTr("Set as wallpaper") },
                    { keys: "Ctrl+.", action: qsTr("Stop") },
                    { keys: "Ctrl+N", action: qsTr("New shader") },
                    { keys: "Ctrl+Tab", action: qsTr("Next tab") },
                    { keys: "F1", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Ctrl+Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    id: helpRow
                    required property var modelData
                    spacing: 24
                    Label {
                        Layout.preferredWidth: 100
                        text: helpRow.modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: helpRow.modelData.action }
                }
            }
        }
    }
}
