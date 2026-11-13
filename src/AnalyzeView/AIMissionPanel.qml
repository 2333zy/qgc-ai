/**
 * @file AIMissionPanel.qml
 * @brief Uploaded mission facts and the human's single takeoff authorization.
 * @author Codex
 * @date 2026-11-11
 * @ingroup AnalyzeView
 */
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
    readonly property var missionPlan: execution.missionPlan || {}
    readonly property bool awaitingConfirmation: execution.state === "awaiting_confirmation"
        && !execution.awaitingExplanation
    property bool detailsExpanded: false
    property bool showActions: true

    visible: !!execution.requestId && !execution.awaitingExplanation
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.window
    border.color: execution.state === "started" ? panelPalette.colorGreen : panelPalette.warningText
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

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Source: synchronized aircraft mission")
            font.bold: true
            wrapMode: Text.WordWrap
        }

        QGCLabel {
            objectName: "missionPlanSummary"
            Layout.fillWidth: true
            text: root.missionPlan.summaryText || ""
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        QGCLabel {
            objectName: "missionMonitoringTopics"
            Layout.fillWidth: true
            readonly property var labels: ({ battery: qsTr("电池"), gps: qsTr("GPS"),
                                            route: qsTr("航线 / 航向"), attitude: qsTr("姿态") })
            text: qsTr("本次关注：%1").arg((root.execution.monitoringTopics || []).map(function(topic) {
                return labels[topic] || topic
            }).join("、") || qsTr("未选择额外关注点"))
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.execution.flightId
            text: qsTr("飞行编号：%1").arg(root.execution.flightId || "")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }

        QGCLabel {
            objectName: "missionPlanUnknowns"
            Layout.fillWidth: true
            visible: text.length > 0
            text: (root.missionPlan.unknowns || []).join("\n")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            font.pointSize: ScreenTools.smallFontPointSize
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
                text: qsTr("Confirmation: %1\nExpires: %2")
                    .arg(root.execution.requestId || "—").arg(root.execution.expiresAtUtc || "—")
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                font.pointSize: ScreenTools.smallFontPointSize
            }

            Repeater {
                model: root.missionPlan.steps || []
                delegate: QGCLabel {
                    required property var modelData
                    Layout.fillWidth: true
                    text: qsTr("Item %1 | command %2 | frame %3\nParameters: %4")
                        .arg(modelData.sequenceNumber).arg(modelData.command).arg(modelData.frame)
                        .arg(JSON.stringify(modelData.parameters || []))
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAnywhere
                    font.pointSize: ScreenTools.smallFontPointSize
                }
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: root.awaitingConfirmation && root.showActions
            text: qsTr("Review the route, then click Take off to request mission mode and normal arming. "
                + "QGC checks the current flight-controller permission when you click.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: panelPalette.warningText
        }

        Flow {
            Layout.fillWidth: true
            Layout.preferredHeight: childrenRect.height
            visible: root.awaitingConfirmation && root.showActions
            spacing: ScreenTools.defaultFontPixelWidth

            QGCButton {
                objectName: "cancelMissionExecutionButton"
                text: qsTr("Cancel request")
                onClicked: root.taskService.cancelMissionExecution(root.execution.requestId)
            }
            QGCButton {
                objectName: "confirmMissionExecutionButton"
                text: qsTr("Take off")
                enabled: root.awaitingConfirmation && !!root.execution.requestId
                onClicked: root.taskService.confirmMissionExecution(root.execution.requestId)
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: root.execution.state === "setting_mode" || root.execution.state === "arming"
                || root.execution.state === "waiting_takeoff" || root.execution.state === "unverified"
            text: qsTr("Use QGC flight controls to take over or stop the flight. "
                + "Closing this page does not cancel commands already sent.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: root.execution.state === "started"
            text: qsTr("Start confirmed at %1. Subsequent flight states are shown in Current flight.")
                .arg(root.execution.startedAtUtc || "—")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
    }
}
