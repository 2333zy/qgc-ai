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
    readonly property var telemetry: session.telemetry || ({})
    readonly property bool startupInProgress: session.startupState === "setting_mode"
        || session.startupState === "arming" || session.startupState === "waiting_takeoff"
    property bool detailsExpanded: false

    visible: !!session.flightId
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.window
    border.color: session.state === "observation_interrupted" ? panelPalette.warningText : panelPalette.text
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

        QGCLabel {
            objectName: "flightSessionCompletion"
            Layout.fillWidth: true
            text: root.session.missionCompletion === "confirmed"
                ? qsTr("Mission completion: explicitly confirmed by the flight controller")
                : qsTr("Mission completion: unconfirmed")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Takeoff confirmed: %1\nOn-ground observed: %2\nObservation ended: %3")
                .arg(root.session.takeoffConfirmedAtUtc || "—").arg(root.session.landedObservedAtUtc || "—")
                .arg(root.session.observationEndedAtUtc || "—")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            font.pointSize: ScreenTools.smallFontPointSize
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.session.hadObservationGap
            text: qsTr("This session contains observation gaps. Events during those gaps remain unknown.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: panelPalette.warningText
        }

        QGCButton {
            text: root.detailsExpanded ? qsTr("Hide flight details") : qsTr("View flight details")
            onClicked: root.detailsExpanded = !root.detailsExpanded
        }

        QGCLabel {
            objectName: "flightTelemetryCount"
            Layout.fillWidth: true
            text: qsTr("Telemetry samples: %1").arg(root.telemetry.sampleCount || 0)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.telemetry.truncated
            text: qsTr("The recording limit was reached; %1 samples were not stored.").arg(root.telemetry.droppedCount || 0)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: panelPalette.warningText
        }

        QGCLabel {
            objectName: "flightRecordStorage"
            Layout.fillWidth: true
            text: root.session.storage === "saved" ? qsTr("Flight data saved to a local file.")
                : root.session.storage === "saving" ? qsTr("Saving flight data…")
                : root.session.storage === "error" ? qsTr("Save failed: %1").arg(root.session.saveError || "")
                : qsTr("Recording in memory; data will be saved when observation ends.")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            color: root.session.storage === "error" ? panelPalette.warningText : panelPalette.text
        }

        QGCLabel {
            objectName: "flightRecordPath"
            Layout.fillWidth: true
            visible: !!root.session.recordPath
            text: qsTr("File: %1").arg(root.session.recordPath || "")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            font.pointSize: ScreenTools.smallFontPointSize
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.session.reportError
            text: root.session.reportError || ""
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: panelPalette.warningText
        }

        QGCButton {
            objectName: "retryFlightRecordSaveButton"
            visible: root.session.storage === "error" && !root.session.observing
            text: qsTr("Retry saving")
            onClicked: root.sessionService.retrySave(root.session.flightId)
        }

        QGCButton {
            visible: root.session.storage === "saved"
            text: qsTr("Open saved folder")
            onClicked: Qt.openUrlExternally(root.session.recordDirectoryUrl)
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.detailsExpanded

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Confirmed: %1\nRequest: %2\nAuthorization: %3\nRoute fingerprint: %4")
                    .arg(root.session.confirmedAtUtc || "—").arg(root.session.requestId || "—")
                    .arg(root.session.missionReadiness && root.session.missionReadiness.source === "flight_controller"
                         ? qsTr("Flight-controller mission permission") : root.session.checkId || "—")
                    .arg(root.session.routeContentHash || "—")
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

            QGCLabel {
                Layout.fillWidth: true
                visible: root.session.routeReferenceValid === false
                text: qsTr("The current mission cannot be verified against the initial route.")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: panelPalette.warningText
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Recent flight events")
                font.bold: true
            }

            Repeater {
                model: root.detailsExpanded ? (root.session.events || []).slice(-8) : []
                delegate: QGCLabel {
                    required property var modelData
                    Layout.fillWidth: true
                    text: qsTr("+%1 s: %2").arg((modelData.offsetMs / 1000).toFixed(1)).arg(modelData.text)
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAnywhere
                    font.pointSize: ScreenTools.smallFontPointSize
                }
            }

            QGCLabel {
                Layout.fillWidth: true
                visible: !!root.session.eventsTruncated
                text: qsTr("The in-memory event limit was reached; the event list is incomplete.")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: panelPalette.warningText
            }
        }

        QGCButton {
            objectName: "endFlightObservationButton"
            visible: !!root.session.observing && !root.startupInProgress && root.session.state === "observation_interrupted"
            text: qsTr("End observation (does not stop the aircraft)")
            Layout.maximumWidth: parent.width
            onClicked: root.sessionService.endObservation(root.session.flightId)
        }

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Closing this page keeps recording. Data is saved when observation ends; restarting QGC does not restore an unfinished flight.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            font.pointSize: ScreenTools.smallFontPointSize
        }
    }
}
