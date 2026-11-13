/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

/**
 * @file AIAssistantView.qml
 * @brief Retained AI conversations, verified mission upload facts and human flight proposals.
 * @author Codex (M1/M3/M4 updates)
 * @date 2026-11-12 (M4 updates)
 * @ingroup AnalyzeView
 */
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Controllers
import QGroundControl.Palette
import QGroundControl.ScreenTools

Item {
    id: root
    property bool compactMode: false
    property bool tasksExpanded: true
    readonly property var localDraft: QGroundControl.missionPlanningService.draft
    property string queuedUploadId: ""
    property string explainedUploadId: ""
    property int uploadExplanationAttempts: 0

    QGCPalette {
        id: qgcPal
    }

    AIDiagnosticController {
        id: aiController
    }

    Component.onCompleted: {
        const upload = QGroundControl.missionPlanningService.uploadState
        if (upload.verified) {
            root.queuedUploadId = upload.uploadId
            uploadExplanationTimer.restart()
        }
    }

    ColumnLayout {
        id:      pageRoot
        anchors.fill: parent
        spacing: ScreenTools.defaultFontPixelHeight * 0.5

        readonly property string _initialTranscript:
            qsTr("可询问 PX4 状态，或提供 WGS84 经纬度、高度和速度，让 AI 生成本地航线草稿。草稿应用、上传和起飞均需人工操作。")
        property bool _transcriptStarted: false
        property bool _answerStreaming:   false

        function appendTranscript(speaker, message) {
            const trimmedMessage = (message || "").trim()
            if (trimmedMessage.length === 0) {
                return
            }

            _answerStreaming = false
            if (!_transcriptStarted) {
                transcript.text = ""
                _transcriptStarted = true
            }
            transcript.text += speaker + ": " + trimmedMessage + "\n\n"
            transcriptScrollTimer.start()
        }

        function appendAnswerDelta(delta) {
            if (!delta || delta.length === 0) {
                return
            }
            if (!_transcriptStarted) {
                transcript.text = ""
                _transcriptStarted = true
            }
            if (!_answerStreaming) {
                transcript.text += qsTranslate("AIDiagnosticPage", "AI") + ": "
                _answerStreaming = true
            }
            transcript.text += delta
            transcriptScrollTimer.start()
        }

        function finalizeAnswer(answer) {
            const trimmedAnswer = (answer || "").trim()
            if (trimmedAnswer.length === 0) {
                return
            }
            if (_answerStreaming) {
                const prefix = qsTranslate("AIDiagnosticPage", "AI") + ": "
                const prefixIndex = transcript.text.lastIndexOf(prefix)
                if (prefixIndex >= 0) {
                    transcript.text = transcript.text.substring(0, prefixIndex) + prefix + trimmedAnswer + "\n\n"
                } else {
                    appendTranscript(qsTranslate("AIDiagnosticPage", "AI"), trimmedAnswer)
                }
                _answerStreaming = false
            } else {
                appendTranscript(qsTranslate("AIDiagnosticPage", "AI"), trimmedAnswer)
            }
            transcriptScrollTimer.start()
        }

        function resetSession() {
            _transcriptStarted = false
            _answerStreaming = false
            transcript.text = _initialTranscript
            consoleEvidence.text = ""
            transcriptScrollTimer.start()
        }

        function askQuestion() {
            const question = questionInput.text.trim()
            if (question.length === 0) {
                return
            }
            appendTranscript(qsTranslate("AIDiagnosticPage", "You"), question)
            questionInput.text = ""
            aiController.askWithEvidence(question, consoleEvidence.text)
        }

        function explainVerifiedUpload() {
            const upload = QGroundControl.missionPlanningService.uploadState
            if (!root.queuedUploadId || !upload.verified || upload.uploadId !== root.queuedUploadId) {
                root.queuedUploadId = ""
                return
            }
            if (aiController.busy) {
                return
            }
            const vehicle = QGroundControl.multiVehicleManager.activeVehicle
            if (!vehicle || vehicle.id !== upload.vehicleId) {
                root.queuedUploadId = ""
                return
            }
            // The first MISSION_CURRENT can follow readback. Allow up to three seconds for its first sample.
            if (QGroundControl.flightTaskService.missionReadiness.currentMissionIndex < 0
                    && root.uploadExplanationAttempts < 6) {
                root.uploadExplanationAttempts++
                uploadExplanationTimer.restart()
                return
            }
            root.explainedUploadId = root.queuedUploadId
            root.queuedUploadId = ""
            pageRoot.appendTranscript(qsTr("QGC"), qsTr("航线上传与回读核对通过，正在准备飞机实际任务的说明。"))
            aiController.ask(qsTr("我要执行刚刚上传并核实的航线，请说明飞行顺序并准备起飞确认"))
        }

        Connections {
            target: QGroundControl.missionPlanningService
            function onUploadStateChanged() {
                const upload = QGroundControl.missionPlanningService.uploadState
                if (!upload.verified) {
                    root.queuedUploadId = ""
                    return
                }
                if (upload.uploadId !== root.explainedUploadId) {
                    root.queuedUploadId = upload.uploadId
                    root.uploadExplanationAttempts = 0
                    uploadExplanationTimer.restart()
                }
            }
        }

        Timer {
            id: uploadExplanationTimer
            interval: 500
            onTriggered: pageRoot.explainVerifiedUpload()
        }

        Connections {
            target: aiController

            function onBusyChanged() {
                if (!aiController.busy && root.queuedUploadId) {
                    uploadExplanationTimer.restart()
                }
            }

            function onAnswerReady(answer) {
                pageRoot.appendTranscript(qsTranslate("AIDiagnosticPage", "AI"), answer)
            }

            function onAnswerDelta(delta) {
                pageRoot.appendAnswerDelta(delta)
            }

            function onAnswerFinalized(answer) {
                pageRoot.finalizeAnswer(answer)
            }

            function onRequestFailed(errorText) {
                pageRoot.appendTranscript(qsTranslate("AIDiagnosticPage", "AI"), errorText)
            }

            function onConversationCleared() {
                pageRoot.resetSession()
            }
        }

        Timer {
            id:       transcriptScrollTimer
            interval: 0
            repeat:   false

            onTriggered: {
                if (transcriptFlickable.contentHeight > transcriptFlickable.height) {
                    transcriptFlickable.contentY = transcriptFlickable.contentHeight - transcriptFlickable.height
                } else {
                    transcriptFlickable.contentY = 0
                }
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            text: aiController.activeVehicleStatusText
            color: aiController.activeVehicleSupported ? qgcPal.text : qgcPal.warningText
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }

        Flow {
            Layout.fillWidth: true
            Layout.preferredHeight: childrenRect.height
            spacing: ScreenTools.defaultFontPixelWidth * 0.5

            QGCButton {
                visible: root.compactMode
                text: root.tasksExpanded ? qsTr("Hide flight panels") : qsTr("Flight tasks and reports")
                onClicked: root.tasksExpanded = !root.tasksExpanded
            }
            QGCButton {
                objectName: "aiSettingsButton"
                text: qsTranslate("AIDiagnosticPage", "Settings")
                enabled: !aiController.busy
                onClicked: mainWindow.showSettingsTool(qsTranslate("AIDiagnosticPage", "AI Assistant"))
            }
            QGCButton {
                text: qsTranslate("AIDiagnosticPage", "Clear")
                enabled: (pageRoot._transcriptStarted || consoleEvidence.text.length > 0) && !aiController.busy
                onClicked: aiController.clearConversation()
            }
        }

        Rectangle {
            objectName: "aiLocalMissionDraftCard"
            visible: QGroundControl.missionPlanningService.hasDraft
            Layout.fillWidth: true
            implicitHeight: draftCardContent.implicitHeight + ScreenTools.defaultFontPixelHeight
            color: qgcPal.windowShade
            border.color: qgcPal.buttonHighlight
            radius: 3

            ColumnLayout {
                id: draftCardContent
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: ScreenTools.defaultFontPixelHeight * 0.5
                spacing: ScreenTools.defaultFontPixelHeight * 0.25
                QGCLabel {
                    objectName: "aiLocalMissionDraftStatus"
                    Layout.fillWidth: true
                    text: qsTr("本地草稿 · 版本 %1 · %2 个航点")
                        .arg(root.localDraft.revision || 0)
                        .arg(root.localDraft.mission ? root.localDraft.mission.waypoints.length : 0)
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                    font.bold: true
                }
                QGCLabel {
                    Layout.fillWidth: true
                    text: root.localDraft.hasUnappliedRequirements
                        ? qsTr("返航高度要求待核实；请先核对并设置，再上传航线。")
                        : qsTr("请查看地图并确认“应用并上传”；核实后 AI 将说明任务，起飞仍由你确认。")
                    wrapMode: Text.WordWrap
                }
                QGCButton {
                    objectName: "aiPreviewMissionDraftButton"
                    text: qsTr("查看草稿 / 地图")
                    Layout.fillWidth: true
                    onClicked: QGroundControl.missionPlanningService.requestPreview()
                }
            }
        }

        MissionReturnPanel {
            objectName: "aiMissionReturnPanel"
            Layout.fillWidth: true
        }

        MissionUploadPanel {
            objectName: "aiMissionUploadPanel"
            Layout.fillWidth: true
        }

        QGCFlickable {
            Layout.fillWidth: true
            visible: !root.compactMode || root.tasksExpanded
            Layout.preferredHeight: Math.min(taskPanels.implicitHeight, pageRoot.height * 0.4)
            contentWidth: width
            contentHeight: taskPanels.implicitHeight
            clip: true

            ColumnLayout {
                id: taskPanels
                width: parent.width
                spacing: ScreenTools.defaultFontPixelHeight * 0.5

                QGCLabel {
                    objectName: "missionReadinessStatus"
                    Layout.fillWidth: true
                    readonly property var readiness: QGroundControl.flightTaskService.missionReadiness
                    visible: !QGroundControl.multiVehicleManager.activeVehicle
                        || !QGroundControl.multiVehicleManager.activeVehicle.armed
                    text: (readiness.statusText || "") + ((readiness.reasons || []).length
                        ? "\n" + readiness.reasons.join("\n") : "")
                    color: readiness.canConfirm ? qgcPal.text : qgcPal.warningText
                    textFormat: Text.PlainText
                    wrapMode: Text.WordWrap
                }

                AIMissionPanel { id: missionPanel; objectName: "aiMissionPanel"; Layout.fillWidth: true }
                AIFlightFollowupPanel { objectName: "aiFlightFollowupPanel"; Layout.fillWidth: true }
                AIFlightSessionPanel { Layout.fillWidth: true }
                AIFlightLogAnalysisPanel { Layout.fillWidth: true }
                AIFlightReportPanel { Layout.fillWidth: true }
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            visible:          !aiController.configured
            text: qsTr("请配置支持工具调用的 AI 接口和模型，以使用自然语言规划和诊断。已有航线也可使用本地说明和人工起飞确认。")
            color:            qgcPal.warningText
            wrapMode:         Text.WordWrap
        }

        QGCLabel {
            Layout.fillWidth: true
            visible:          aiController.busy
            text: aiController.pendingActionAvailable ? qsTr("等待工具确认…") : qsTr("AI 正在处理请求…")
            wrapMode:         Text.WordWrap
        }

        Rectangle {
            Layout.fillWidth:       true
            Layout.preferredHeight: approvalColumn.implicitHeight + ScreenTools.defaultFontPixelHeight
            visible:                aiController.pendingActionAvailable
            color:                  qgcPal.window
            border.color:           qgcPal.warningText
            border.width:           1
            radius:                 3

            ColumnLayout {
                id:              approvalColumn
                anchors.fill:    parent
                anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75
                spacing:         ScreenTools.defaultFontPixelHeight * 0.3

                QGCLabel {
                    Layout.fillWidth: true
                    text:             aiController.pendingActionTitle
                    font.bold:        true
                    color:            qgcPal.warningText
                }

                QGCLabel {
                    Layout.fillWidth: true
                    text:             aiController.pendingActionDescription
                    wrapMode:         Text.WordWrap
                }

                QGCLabel {
                    Layout.fillWidth: true
                    text:             aiController.pendingActionCommand
                    wrapMode:         QGCLabel.WrapAnywhere
                    font.family:      ScreenTools.fixedFontFamily
                    font.pointSize:   ScreenTools.smallFontPointSize
                }

                QGCLabel {
                    Layout.fillWidth: true
                    text:             aiController.pendingActionRisk
                    wrapMode:         Text.WordWrap
                    color:            qgcPal.warningText
                }

                RowLayout {
                    Layout.fillWidth: true

                    Item { Layout.fillWidth: true }

                    QGCButton {
                        text:      qsTranslate("AIDiagnosticPage", "Reject")
                        onClicked: aiController.rejectPendingAction()
                    }

                    QGCButton {
                        text:      qsTranslate("AIDiagnosticPage", "Approve")
                        onClicked: aiController.approvePendingAction()
                    }
                }
            }
        }

        QGCFlickable {
            id:                transcriptFlickable
            Layout.fillWidth:  true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            contentWidth:      transcript.width
            contentHeight:     transcript.height
            clip:              true

            TextArea.flickable: TextArea {
                id:                transcript
                objectName:        "aiTranscript"
                width:             transcriptFlickable.width
                readOnly:          true
                text:              pageRoot._initialTranscript
                textFormat:        TextEdit.PlainText
                wrapMode:          TextEdit.Wrap
                color:             qgcPal.text
                selectedTextColor: qgcPal.windowShade
                selectionColor:    qgcPal.text
                font.pointSize:    ScreenTools.defaultFontPointSize

                background: Rectangle { color: qgcPal.windowShade }
            }
        }

        ColumnLayout {
            id:               evidenceSection
            Layout.fillWidth: true
            spacing:          ScreenTools.defaultFontPixelHeight * 0.25
            property bool expanded: false

            RowLayout {
                Layout.fillWidth: true

                QGCButton {
                    text: evidenceSection.expanded ? qsTranslate("AIDiagnosticPage", "Hide Console evidence") : qsTranslate("AIDiagnosticPage", "Attach Console evidence…")
                    enabled: !aiController.busy
                    onClicked: evidenceSection.expanded = !evidenceSection.expanded
                }

                QGCLabel {
                    Layout.fillWidth: true
                    visible:          !evidenceSection.expanded && consoleEvidence.text.length > 0
                    text:             qsTranslate("AIDiagnosticPage", "Console evidence attached (%1 characters)").arg(consoleEvidence.text.length)
                    color:            qgcPal.text
                    elide:            Text.ElideRight
                }
            }

            QGCLabel {
                Layout.fillWidth: true
                visible:          evidenceSection.expanded
                text:             qsTranslate("AIDiagnosticPage", "Only pasted text is sent. Remove secrets and unrelated logs first; QGroundControl never collects Console output in the background.")
                color:            qgcPal.warningText
                wrapMode:         Text.WordWrap
                font.pointSize:   ScreenTools.smallFontPointSize
            }

            TextArea {
                id:                     consoleEvidence
                Layout.fillWidth:       true
                Layout.preferredHeight: ScreenTools.defaultFontPixelHeight * 6
                visible:                evidenceSection.expanded
                enabled:                !aiController.busy
                placeholderText:        qsTranslate("AIDiagnosticPage", "Paste PX4 Console evidence here…")
                textFormat:             TextEdit.PlainText
                wrapMode:               TextEdit.Wrap
                selectByMouse:          true
                font.family:            ScreenTools.fixedFontFamily
                font.pointSize:         ScreenTools.smallFontPointSize

                background: Rectangle {
                    color:        qgcPal.window
                    border.color: consoleEvidence.activeFocus ? qgcPal.buttonHighlight : qgcPal.text
                    border.width: consoleEvidence.activeFocus ? 2 : 1
                    radius:       2
                }
            }

            QGCLabel {
                Layout.fillWidth: true
                visible:          evidenceSection.expanded
                text: consoleEvidence.text.length > 12000
                      ? qsTranslate("AIDiagnosticPage", "%1 characters; only the last 12,000 will be sent.").arg(consoleEvidence.text.length)
                      : qsTranslate("AIDiagnosticPage", "%1 / 12,000 characters").arg(consoleEvidence.text.length)
                font.pointSize: ScreenTools.smallFontPointSize
            }
        }

        RowLayout {
            Layout.fillWidth: true

            TextArea {
                id:                     questionInput
                objectName:             "aiQuestionInput"
                Layout.fillWidth:       true
                Layout.minimumHeight:   ScreenTools.implicitTextFieldHeight
                Layout.preferredHeight: Math.min(ScreenTools.implicitTextFieldHeight * 3,
                                                 Math.max(ScreenTools.implicitTextFieldHeight,
                                                          contentHeight + topPadding + bottomPadding))
                enabled:                !aiController.busy
                placeholderText:        qsTr("询问飞机状态，或描述航点坐标、高度、速度来生成草稿…")
                textFormat:             TextEdit.PlainText
                wrapMode:               TextEdit.Wrap
                selectByMouse:          true
                inputMethodHints:       Qt.ImhMultiLine
                color:                  qgcPal.text
                selectedTextColor:      qgcPal.windowShade
                selectionColor:         qgcPal.text
                font.pointSize:         ScreenTools.defaultFontPointSize
                padding:                ScreenTools.defaultFontPixelWidth * 0.75
                activeFocusOnPress:     true

                background: Rectangle {
                    color:        qgcPal.window
                    border.color: questionInput.activeFocus ? qgcPal.buttonHighlight : qgcPal.buttonBorder
                    border.width: questionInput.activeFocus ? 2 : 1
                    radius:       2
                }
            }

            QGCButton {
                objectName: "aiSendQuestionButton"
                text:      qsTranslate("AIDiagnosticPage", "Ask")
                visible:   !aiController.busy
                enabled: (aiController.configured || aiController.isMissionExecutionRequest(questionInput.text))
                         && questionInput.text.trim().length > 0
                         && (aiController.activeVehicleSupported || !aiController.activeVehicleAvailable)
                onClicked: pageRoot.askQuestion()
            }

            QGCButton {
                text:      qsTranslate("AIDiagnosticPage", "Cancel")
                visible:   aiController.busy
                enabled:   aiController.busy
                onClicked: aiController.cancel()
            }
        }
    }
}
