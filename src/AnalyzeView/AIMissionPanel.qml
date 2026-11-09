import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Rectangle {
    id: root
    property var taskService: QGroundControl.flightTaskService
    readonly property var execution: taskService.missionExecution
    readonly property bool awaitingConfirmation: execution.state === "awaiting_confirmation"
    property bool reviewed: false
    property bool detailsExpanded: false
    property string reviewedRequestId: ""

    visible: !!execution.requestId
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.window
    border.color: execution.state === "started" ? panelPalette.colorGreen : panelPalette.warningText
    border.width: 1
    radius: 3

    onExecutionChanged: {
        if (execution.requestId !== reviewedRequestId || !awaitingConfirmation) {
            reviewed = false
            reviewedRequestId = execution.requestId || ""
        }
    }
    Component.onCompleted: reviewedRequestId = execution.requestId || ""

    Connections {
        target: root.taskService
        function onMissionExecutionChanged() {
            root.reviewed = false
            root.reviewedRequestId = root.execution.requestId || ""
        }
    }

    QGCPalette { id: panelPalette }

    function actionName(command) {
        if (command === 22) return qsTr("Takeoff")
        if (command === 16) return qsTr("Waypoint")
        if (command === 20) return qsTr("Return to launch")
        if (command === 21) return qsTr("Land")
        if (command === 178) return qsTr("Change speed")
        return qsTr("Mission action %1").arg(command)
    }

    function altitudeReference(frame) {
        if (frame === 3 || frame === 6) return qsTr("above Home")
        if (frame === 0 || frame === 5) return qsTr("AMSL")
        if (frame === 10 || frame === 11) return qsTr("above terrain")
        return qsTr("reference frame %1").arg(frame)
    }

    ColumnLayout {
        id: content
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75
        spacing: ScreenTools.defaultFontPixelHeight * 0.3

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Mission execution")
            font.bold: true
        }

        QGCLabel {
            objectName: "missionExecutionStatus"
            Layout.fillWidth: true
            text: root.execution.statusText || ""
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Aircraft %1 | mission items %2 | current item %3")
                .arg(root.execution.vehicleId === undefined ? "—" : root.execution.vehicleId)
                .arg(root.execution.mission ? root.execution.mission.itemCount : "—")
                .arg(root.execution.mission ? root.execution.mission.currentIndex : "—")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        Repeater {
            model: root.execution.reasons || []
            delegate: QGCLabel {
                required property string modelData
                Layout.fillWidth: true
                text: modelData
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                color: panelPalette.warningText
            }
        }

        QGCButton {
            text: root.detailsExpanded ? qsTr("Hide route details") : qsTr("View route details")
            onClicked: root.detailsExpanded = !root.detailsExpanded
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.detailsExpanded

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Check: %1\nConfirmation expires: %2").arg(root.execution.checkId || "—").arg(root.execution.expiresAtUtc || "—")
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                font.pointSize: ScreenTools.smallFontPointSize
            }

            Repeater {
                model: root.execution.mission ? root.execution.mission.items : []
                delegate: QGCLabel {
                    required property var modelData
                    Layout.fillWidth: true
                    text: {
                        const coordinate = modelData.coordinate || {}
                        const title = qsTr("Item %1: %2").arg(modelData.sequenceNumber).arg(root.actionName(modelData.command))
                        if (modelData.command === 20) return title
                        if (modelData.command === 178) return title + "\n" + qsTr("Speed %1 m/s").arg(modelData.parameters[1])
                        return title + "\n" + qsTr("%1, %2 | altitude %3 m (%4)")
                            .arg(coordinate.latitude).arg(coordinate.longitude).arg(coordinate.altitude)
                            .arg(root.altitudeReference(modelData.frame))
                    }
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAnywhere
                    font.pointSize: ScreenTools.smallFontPointSize
                }
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: root.awaitingConfirmation
            text: qsTr("Confirming requests mission mode and arming, which can start takeoff. These trial checks cover only part of preflight; review the route and flight area in QGC first.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: panelPalette.warningText
        }

        RowLayout {
            Layout.fillWidth: true
            visible: root.awaitingConfirmation

            QGCCheckBox {
                objectName: "missionReviewCheckBox"
                checked: root.reviewed
                onClicked: root.reviewed = checked
            }
            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("I have reviewed the route and completed the remaining preflight checks.")
                wrapMode: Text.WordWrap
            }
        }

        Flow {
            Layout.fillWidth: true
            Layout.preferredHeight: childrenRect.height
            visible: root.awaitingConfirmation
            spacing: ScreenTools.defaultFontPixelWidth

            QGCButton {
                objectName: "cancelMissionExecutionButton"
                text: qsTr("Cancel request")
                onClicked: root.taskService.cancelMissionExecution(root.execution.requestId)
            }
            QGCButton {
                objectName: "confirmMissionExecutionButton"
                text: qsTr("Confirm and start mission")
                enabled: root.awaitingConfirmation && root.reviewed && root.reviewedRequestId === root.execution.requestId
                onClicked: root.taskService.confirmMissionExecution(root.reviewedRequestId)
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: root.execution.state === "setting_mode" || root.execution.state === "arming"
                || root.execution.state === "waiting_takeoff" || root.execution.state === "unverified"
            text: qsTr("Use QGC flight controls to take over or stop the flight. Closing this page does not cancel commands already sent.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: root.execution.state === "started"
            text: qsTr("Start confirmed at %1. Subsequent flight states are shown in Current flight.").arg(root.execution.startedAtUtc || "—")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
    }
}
