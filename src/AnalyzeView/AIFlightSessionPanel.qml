import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Rectangle {
    id: root
    property var sessionService: QGroundControl.flightTaskService.sessions
    readonly property var session: sessionService.currentSession
    property bool detailsExpanded: false

    visible: !!session.flightId
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.window
    border.color: panelPalette.text
    border.width: 1
    radius: 3

    QGCPalette { id: panelPalette }

    ColumnLayout {
        id: content
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75
        spacing: ScreenTools.defaultFontPixelHeight * 0.3

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Current flight")
            font.bold: true
        }

        QGCLabel {
            objectName: "flightSessionStatus"
            Layout.fillWidth: true
            text: root.session.statusText || ""
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Aircraft %1 | session %2").arg(root.session.vehicleId === undefined ? "—" : root.session.vehicleId)
                .arg(root.session.flightId || "—")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        QGCButton {
            text: root.detailsExpanded ? qsTr("Hide flight details") : qsTr("View flight details")
            onClicked: root.detailsExpanded = !root.detailsExpanded
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.detailsExpanded

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Confirmed: %1\nRequest: %2\nPreflight check: %3\nRoute fingerprint: %4")
                    .arg(root.session.confirmedAtUtc || "—").arg(root.session.requestId || "—")
                    .arg(root.session.checkId || "—").arg(root.session.routeContentHash || "—")
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                font.pointSize: ScreenTools.smallFontPointSize
            }

            QGCLabel {
                Layout.fillWidth: true
                text: root.session.startupStatusText || ""
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Flight sessions remain available when this page is closed, until QGC exits.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            font.pointSize: ScreenTools.smallFontPointSize
        }
    }
}
