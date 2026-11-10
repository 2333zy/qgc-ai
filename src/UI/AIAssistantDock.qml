import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore

import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Rectangle {
    id: root
    objectName: "aiAssistantDock"
    property bool opened: false
    property real availableWidth: parent ? parent.width : 0
    property alias preferredWidth: dockSettings.panelWidth
    readonly property real minimumPanelWidth: ScreenTools.defaultFontPixelWidth * 40
    readonly property real minimumWorkspaceWidth: ScreenTools.defaultFontPixelWidth * 50
    readonly property bool overlayMode: availableWidth < minimumPanelWidth + minimumWorkspaceWidth
    readonly property real maximumPanelWidth: Math.max(minimumPanelWidth,
        Math.min(availableWidth * 0.65, availableWidth - minimumWorkspaceWidth))
    property bool _loaded: false
    readonly property var assistant: assistantLoader.item

    width: !opened ? 0 : overlayMode ? availableWidth : boundedWidth(preferredWidth)
    visible: opened
    color: dockPalette.window
    clip: true

    function boundedWidth(value) {
        return Math.max(minimumPanelWidth, Math.min(maximumPanelWidth,
            isFinite(value) ? value : minimumPanelWidth))
    }

    onOpenedChanged: {
        if (opened) _loaded = true
    }

    Settings {
        id: dockSettings
        category: "AIAssistantDock"
        property real panelWidth: ScreenTools.defaultFontPixelWidth * 52
    }

    QGCPalette { id: dockPalette }

    // Consume empty-space clicks and wheel events before they can reach the map.
    DeadMouseArea { anchors.fill: parent }

    Rectangle {
        id: resizeHandle
        objectName: "aiAssistantResizeHandle"
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: root.overlayMode ? 1 : Math.max(6, ScreenTools.defaultFontPixelWidth * 0.75)
        color: resizeMouse.containsMouse || resizeMouse.pressed ? dockPalette.buttonHighlight : dockPalette.windowShade

        MouseArea {
            id: resizeMouse
            anchors.fill: parent
            enabled: !root.overlayMode
            hoverEnabled: true
            preventStealing: true
            cursorShape: Qt.SizeHorCursor
            property real pressX: 0
            property real pressWidth: 0
            onPressed: (mouse) => {
                pressX = mapToItem(null, mouse.x, mouse.y).x
                pressWidth = root.width
            }
            onPositionChanged: (mouse) => {
                if (pressed) root.preferredWidth = root.boundedWidth(pressWidth + pressX - mapToItem(null, mouse.x, mouse.y).x)
            }
        }
    }

    Rectangle {
        id: header
        anchors.left: resizeHandle.right
        anchors.right: parent.right
        anchors.top: parent.top
        height: ScreenTools.toolbarHeight
        color: dockPalette.toolbarBackground

        RowLayout {
            anchors.fill: parent
            anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("AI Flight Assistant")
                font.bold: true
                elide: Text.ElideRight
            }

            QGCButton {
                objectName: "closeAIAssistantButton"
                text: qsTr("Collapse")
                onClicked: root.opened = false
            }
        }
    }

    Loader {
        id: assistantLoader
        anchors.left: resizeHandle.right
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75
        active: root._loaded
        source: "qrc:/qml/QGroundControl/AnalyzeView/AIAssistantView.qml"
        onLoaded: item.compactMode = true
    }
}
