import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Rectangle {
    id: root
    property var sessionService: QGroundControl.flightTaskService.sessions
    readonly property var reportSession: sessionService.latestReportSession
    readonly property var report: reportSession.report || ({})
    readonly property var quality: report.dataQuality || ({})
    readonly property var metrics: report.metrics || ({})
    readonly property var timeRange: report.timeRange || ({})
    property bool detailsExpanded: false

    visible: !!report.flightId
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.window
    border.color: quality.state === "partial" || report.status === "partial" ? panelPalette.warningText : panelPalette.text
    border.width: 1
    radius: 3

    function number(value, decimals) {
        return typeof value === "number" && isFinite(value) ? value.toFixed(decimals) : qsTr("Unavailable")
    }

    function time(value) {
        if (!value) return qsTr("Unconfirmed")
        const date = new Date(value)
        return isNaN(date.getTime()) ? qsTr("Unavailable") : date.toLocaleString(Qt.locale(), Locale.ShortFormat)
    }

    QGCPalette { id: panelPalette }

    ColumnLayout {
        id: content
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75
        spacing: ScreenTools.defaultFontPixelHeight * 0.35

        QGCLabel {
            Layout.fillWidth: true
            text: root.report.status === "partial" ? qsTr("Flight report · outcome unconfirmed") : qsTr("Flight report")
            font.bold: true
        }

        QGCLabel {
            objectName: "flightReportIdentity"
            Layout.fillWidth: true
            text: qsTr("Aircraft %1 | flight %2").arg((root.report.vehicleIdentity || {}).systemId === undefined
                ? "—" : root.report.vehicleIdentity.systemId).arg(root.report.flightId || "—")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            font.pointSize: ScreenTools.smallFontPointSize
        }

        QGCLabel {
            objectName: "flightReportConclusion"
            Layout.fillWidth: true
            text: root.report.conclusionText || ""
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }

        QGCLabel {
            objectName: "flightReportCompletion"
            Layout.fillWidth: true
            text: qsTr("Takeoff: %1 | landing and disarming: %2\nMission completion: %3")
                .arg(root.report.takeoffConfirmed ? qsTr("Confirmed") : qsTr("Unconfirmed"))
                .arg(root.report.landingConfirmed ? qsTr("Confirmed") : qsTr("Unconfirmed"))
                .arg(root.report.missionCompletion === "confirmed" ? qsTr("Confirmed") : qsTr("Unconfirmed"))
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }

        QGCLabel {
            objectName: "flightReportQuality"
            Layout.fillWidth: true
            text: root.quality.state === "partial"
                ? qsTr("Data availability: partial; review gaps and missing sources below.")
                : qsTr("Data availability: usable; initial receipt waits are listed below.")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: root.quality.state === "partial" ? panelPalette.warningText : panelPalette.text
        }

        QGCLabel {
            objectName: "flightReportStorage"
            Layout.fillWidth: true
            text: root.reportSession.storage === "saved" ? qsTr("Report and telemetry saved together locally.")
                : root.reportSession.storage === "saving" ? qsTr("Saving report and telemetry…")
                : qsTr("Report is only in memory: %1").arg(root.reportSession.saveError || "")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            color: root.reportSession.storage === "error" ? panelPalette.warningText : panelPalette.text
        }

        QGCButton {
            objectName: "viewFlightReportButton"
            text: root.detailsExpanded ? qsTr("Hide report") : qsTr("View report")
            onClicked: root.detailsExpanded = !root.detailsExpanded
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.detailsExpanded
            spacing: ScreenTools.defaultFontPixelHeight * 0.35

            QGCLabel {
                objectName: "flightReportTimes"
                Layout.fillWidth: true
                text: qsTr("Local time\nObservation started: %1\nTakeoff confirmed: %2\nOn-ground observed: %3\nObservation ended: %4\nObservation span: %5 s\nConfirmed flight span: %6 s")
                    .arg(root.time(root.timeRange.createdAtUtc)).arg(root.time(root.timeRange.takeoffConfirmedAtUtc))
                    .arg(root.time(root.timeRange.landedObservedAtUtc)).arg(root.time(root.timeRange.observationEndedAtUtc))
                    .arg(root.number((root.metrics.observationDuration || {}).value, 1))
                    .arg(root.number((root.metrics.flightDuration || {}).value, 1))
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }

            QGCLabel {
                Layout.fillWidth: true
                visible: !!root.report.startupStatusText
                text: qsTr("Mission start: %1").arg(root.report.startupStatusText || "")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }

            QGCLabel {
                Layout.fillWidth: true
                visible: !!root.quality.hadObservationGap
                text: qsTr("Flight-state observation was interrupted. The complete airborne duration and events inside gaps remain unknown.")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: panelPalette.warningText
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Battery observations")
                font.bold: true
            }

            QGCLabel {
                Layout.fillWidth: true
                visible: !(root.report.batteries || []).length
                text: qsTr("No battery samples were available. Battery values were not inferred from the preflight check.")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }

            Repeater {
                model: root.detailsExpanded ? (root.report.batteries || []) : []
                delegate: QGCLabel {
                    required property var modelData
                    Layout.fillWidth: true
                    text: qsTr("Battery %1 · %2 samples\nFirst / last valid charge: %3% / %4%\nObserved charge drop: %5 percentage points\nMinimum / maximum pack voltage: %6 / %7 V\nMaximum current: %8 A | maximum temperature: %9 °C")
                        .arg(modelData.batteryId).arg(modelData.sampleCount)
                        .arg(root.number(modelData.remaining.first, 0)).arg(root.number(modelData.remaining.last, 0))
                        .arg(root.number(modelData.observedRemainingDrop.value, 0))
                        .arg(root.number(modelData.voltage.minimum, 2)).arg(root.number(modelData.voltage.maximum, 2))
                        .arg(root.number(modelData.current.maximum, 2)).arg(root.number(modelData.temperature.maximum, 1))
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                }
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Battery statistics use valid received samples over the observation, including ground time. First and last values are not necessarily takeoff and landing values.")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.pointSize: ScreenTools.smallFontPointSize
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Data availability")
                font.bold: true
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Stored samples: %1 | dropped: %2 | rejected: %3")
                    .arg(root.quality.storedSampleCount || 0).arg(root.quality.droppedSampleCount || 0)
                    .arg(root.quality.rejectedSampleCount || 0)
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }

            Repeater {
                model: root.detailsExpanded ? (root.quality.sources || []) : []
                delegate: QGCLabel {
                    required property var modelData
                    Layout.fillWidth: true
                    text: qsTr("%1: %2 valid / %3 samples · coverage %4% · freshness budget %5 s\nInitial wait %6 s (budget %7 s) · uncovered after first sample %8 s")
                        .arg(modelData.label).arg(modelData.validSampleCount).arg(modelData.sampleCount)
                        .arg(root.number(typeof modelData.coverageFraction === "number" ? modelData.coverageFraction * 100 : null, 1))
                        .arg(root.number(modelData.freshnessBudgetMs / 1000, 1))
                        .arg(root.number(typeof modelData.initialWaitMs === "number" ? modelData.initialWaitMs / 1000 : null, 3))
                        .arg(root.number(typeof modelData.initialWaitBudgetMs === "number" ? modelData.initialWaitBudgetMs / 1000 : null, 3))
                        .arg(root.number(typeof modelData.uncoveredAfterFirstSampleMs === "number" ? modelData.uncoveredAfterFirstSampleMs / 1000 : null, 3))
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    font.pointSize: ScreenTools.smallFontPointSize
                }
            }

            QGCLabel {
                Layout.fillWidth: true
                text: root.quality.coverageSemantics || ""
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.pointSize: ScreenTools.smallFontPointSize
            }

            QGCLabel {
                Layout.fillWidth: true
                text: root.quality.availabilitySemantics || ""
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.pointSize: ScreenTools.smallFontPointSize
            }

            QGCLabel {
                Layout.fillWidth: true
                visible: !!root.quality.samplesTruncated || !!root.quality.eventsTruncated
                text: qsTr("A recording limit was reached. The stored samples or event timeline are incomplete.")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                color: panelPalette.warningText
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Flight timeline · latest %1 of %2 events")
                    .arg(Math.min((root.report.events || []).length, 40)).arg((root.report.events || []).length)
                wrapMode: Text.WordWrap
                font.bold: true
            }

            Repeater {
                model: root.detailsExpanded ? (root.report.events || []).slice(-40) : []
                delegate: QGCLabel {
                    required property var modelData
                    Layout.fillWidth: true
                    text: qsTr("+%1 s: %2").arg(root.number(modelData.offsetMs / 1000, 1)).arg(modelData.text || "")
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAnywhere
                    font.pointSize: ScreenTools.smallFontPointSize
                }
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Flight-controller message chunks: %1; warning or higher: %2")
                    .arg(root.report.flightControllerMessageCount || 0).arg(root.report.warningMessageChunkCount || 0)
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.bold: true
            }

            Repeater {
                model: root.detailsExpanded ? (root.report.flightControllerMessages || []).slice(-20) : []
                delegate: QGCLabel {
                    required property var modelData
                    Layout.fillWidth: true
                    text: qsTr("+%1 s · severity %2 · sample %3: %4")
                        .arg(root.number(modelData.offsetMs / 1000, 1))
                        .arg(root.number((modelData.severity || {}).value, 0)).arg(modelData.sampleIndex)
                        .arg(modelData.text || "")
                    textFormat: Text.PlainText
                    wrapMode: Text.WrapAnywhere
                    font.pointSize: ScreenTools.smallFontPointSize
                }
            }

            QGCLabel {
                Layout.fillWidth: true
                visible: !!root.report.flightControllerMessageCount
                text: qsTr("Showing the latest 20 message chunks. Long messages are not reassembled; the recording retains the raw samples.")
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.pointSize: ScreenTools.smallFontPointSize
            }

            QGCLabel {
                Layout.fillWidth: true
                text: root.report.scopeText || ""
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                font.pointSize: ScreenTools.smallFontPointSize
            }

            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("Recording: %1").arg(root.reportSession.recordPath || qsTr("Not saved"))
                textFormat: Text.PlainText
                wrapMode: Text.WrapAnywhere
                font.pointSize: ScreenTools.smallFontPointSize
            }

            QGCButton {
                visible: root.reportSession.storage === "saved"
                text: qsTr("Open recording folder")
                onClicked: Qt.openUrlExternally(root.reportSession.recordDirectoryUrl)
            }

            QGCButton {
                visible: root.reportSession.storage === "saved"
                text: qsTr("Open recording file")
                onClicked: Qt.openUrlExternally(root.reportSession.recordFileUrl)
            }
        }
    }
}
