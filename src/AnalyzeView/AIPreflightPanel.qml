import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Controllers
import QGroundControl.Palette
import QGroundControl.ScreenTools

ColumnLayout {
    id: root
    spacing: ScreenTools.defaultFontPixelHeight * 0.3

    property bool detailsExpanded: false
    readonly property var report: localController.report
    readonly property bool hasReport: !!report.checkId

    readonly property var localController: QGroundControl.flightTaskService.preflight
    readonly property var readiness: QGroundControl.flightTaskService.missionReadiness

    QGCPalette { id: panelPalette }

    function statusColor(status) {
        if (status === "blocked") return panelPalette.colorRed
        if (status === "passed") return panelPalette.colorGreen
        return panelPalette.warningText
    }

    function evidenceTime(value) {
        const freshness = value.freshness || {}
        if (freshness.state === "connection_state") {
            return qsTr("Home received: %1; valid for this connection.").arg(freshness.receivedAtUtc)
        }
        if (freshness.receivedAtUtc) {
            return qsTr("Received: %1; age at check: %2 ms").arg(freshness.receivedAtUtc).arg(freshness.ageMs)
        }
        if (freshness.decodedAtUtc) {
            return qsTr("Event report decoded: %1; retained until invalidated.").arg(freshness.decodedAtUtc)
        }
        if (freshness.state === "snapshot") {
            return qsTr("Mission data cached at check time.")
        }
        return qsTr("Reception time unknown")
    }

    RowLayout {
        Layout.fillWidth: true
        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("Local preflight checks")
            font.bold: true
        }
        QGCButton {
            objectName: "runLocalPreflightButton"
            text: root.hasReport ? qsTr("Check again") : qsTr("Start check")
            visible: !localController.busy
            enabled: localController.canCheck && thresholdInput.acceptableInput
            onClicked: {
                localController.minimumBatteryPercent = Number(thresholdInput.text)
                localController.startCheck()
            }
        }
        QGCButton {
            text: qsTr("Cancel check")
            visible: localController.busy
            onClicked: localController.cancel()
        }
    }

    RowLayout {
        Layout.fillWidth: true
        QGCLabel { text: qsTr("Trial minimum charge (%)") }
        QGCTextField {
            id: thresholdInput
            objectName: "preflightBatteryThreshold"
            Layout.preferredWidth: ScreenTools.defaultFontPixelWidth * 7
            text: String(localController.minimumBatteryPercent)
            enabled: !localController.busy
            numericValuesOnly: true
            validator: IntValidator { bottom: 1; top: 100 }
            onEditingFinished: {
                if (acceptableInput) localController.minimumBatteryPercent = Number(text)
                else text = String(localController.minimumBatteryPercent)
            }
        }
        Item { Layout.fillWidth: true }
    }

    QGCLabel {
        Layout.fillWidth: true
        text: qsTr("Trial profile: battery, positioning, Home point, mission route, PX4 mission permission, and flight-controller health. Other preflight and manual checks remain required. Pack voltage is checked for valid data; no voltage threshold is configured.")
        wrapMode: Text.WordWrap
        font.pointSize: ScreenTools.smallFontPointSize
    }

    QGCLabel {
        Layout.fillWidth: true
        text: localController.statusText
        textFormat: Text.PlainText
        wrapMode: Text.WordWrap
        color: root.hasReport && !localController.resultCurrent ? panelPalette.warningText : panelPalette.text
    }

    QGCLabel {
        objectName: "missionReadinessStatus"
        Layout.fillWidth: true
        text: qsTr("Mission readiness: %1").arg(root.readiness.statusText)
        textFormat: Text.PlainText
        font.bold: true
        wrapMode: Text.WordWrap
        color: root.readiness.canConfirm ? panelPalette.colorGreen
            : root.readiness.state === "blocked" ? panelPalette.colorRed : panelPalette.warningText
    }

    QGCLabel {
        objectName: "missionReadinessReasons"
        Layout.fillWidth: true
        visible: root.readiness.reasons.length > 0
        text: root.readiness.reasons.join("\n")
        textFormat: Text.PlainText
        wrapMode: Text.WordWrap
        font.pointSize: ScreenTools.smallFontPointSize
    }

    RowLayout {
        Layout.fillWidth: true
        visible: root.hasReport
        QGCLabel {
            Layout.fillWidth: true
            text: root.hasReport
                ? qsTr("%1 — passed %2, warnings %3, blocked %4, incomplete %5")
                    .arg(root.report.summary.statusText).arg(root.report.summary.passedCount)
                    .arg(root.report.summary.warningCount).arg(root.report.summary.blockedCount).arg(root.report.summary.incompleteCount)
                : ""
            color: root.hasReport ? root.statusColor(root.report.summary.status) : panelPalette.text
            wrapMode: Text.WordWrap
            font.bold: true
        }
        QGCButton {
            text: root.detailsExpanded ? qsTr("Hide results") : qsTr("View results")
            onClicked: root.detailsExpanded = !root.detailsExpanded
        }
    }

    QGCLabel {
        Layout.fillWidth: true
        visible: root.hasReport && !localController.resultCurrent
        text: qsTr("Historical record: run a new check to assess the current state.")
        color: panelPalette.warningText
        wrapMode: Text.WordWrap
    }

    QGCFlickable {
        objectName: "preflightResultsScroll"
        indicatorColor: panelPalette.text
        Layout.fillWidth: true
        Layout.preferredHeight: Math.min(checkColumn.implicitHeight, ScreenTools.defaultFontPixelHeight * 12)
        visible: root.hasReport && root.detailsExpanded
        contentWidth: width
        contentHeight: checkColumn.implicitHeight
        clip: true

        ColumnLayout {
            id: checkColumn
            width: parent.width
            spacing: ScreenTools.defaultFontPixelHeight * 0.5

            QGCLabel {
                Layout.fillWidth: true
                text: root.hasReport
                    ? qsTr("Aircraft %1 | checked %2 | profile %3 v%4 | minimum charge %5%")
                        .arg(root.report.vehicleId).arg(root.report.evaluatedAtUtc)
                        .arg(root.report.profile.id).arg(root.report.profile.version).arg(root.report.profile.minimumBatteryPercent)
                    : ""
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                font.pointSize: ScreenTools.smallFontPointSize
            }

            Repeater {
                model: root.hasReport ? root.report.items : []
                delegate: ColumnLayout {
                    id: checkItem
                    objectName: "preflightCheckItem"
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: ScreenTools.defaultFontPixelHeight * 0.2
                    property bool evidenceExpanded: false

                    RowLayout {
                        Layout.fillWidth: true
                        QGCLabel {
                            Layout.fillWidth: true
                            text: checkItem.modelData.title + " — " + checkItem.modelData.statusText
                            textFormat: Text.PlainText
                            color: root.statusColor(checkItem.modelData.status)
                            font.bold: true
                            wrapMode: Text.WordWrap
                        }
                        QGCButton {
                            text: checkItem.evidenceExpanded ? qsTr("Hide evidence") : qsTr("Evidence")
                            onClicked: checkItem.evidenceExpanded = !checkItem.evidenceExpanded
                        }
                    }
                    QGCLabel {
                        Layout.fillWidth: true
                        text: checkItem.modelData.reason
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                    }
                    QGCLabel {
                        Layout.fillWidth: true
                        visible: checkItem.modelData.status !== "passed"
                        text: qsTr("Next: %1").arg(checkItem.modelData.nextStep)
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                    }
                    QGCLabel {
                        Layout.fillWidth: true
                        visible: checkItem.evidenceExpanded
                        text: qsTr("Criteria: %1").arg(checkItem.modelData.criteria)
                        textFormat: Text.PlainText
                        wrapMode: Text.WordWrap
                    }
                    Repeater {
                        model: checkItem.evidenceExpanded ? checkItem.modelData.evidence : []
                        delegate: QGCLabel {
                            required property var modelData
                            Layout.fillWidth: true
                            text: modelData.label + ": " + modelData.displayValue + "\n"
                                  + modelData.source + "\n" + root.evidenceTime(modelData)
                            textFormat: Text.PlainText
                            wrapMode: Text.WrapAnywhere
                            font.pointSize: ScreenTools.smallFontPointSize
                        }
                    }
                }
            }
        }
    }
}
