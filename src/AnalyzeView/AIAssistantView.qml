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
 * @brief Chat-first assistant with one task-stage card and on-demand mission/ULog details.
 * @author Codex (M1/M3/M4 updates)
 * @date 2026-11-12 (M4 updates)
 * @note 2026-11-13: Compact task presentation and on-demand details.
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
            qsTr("描述想飞的路线，或直接询问飞机状态。任务确认后，由你点击起飞。")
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

        RowLayout {
            Layout.fillWidth: true
            QGCLabel {
                Layout.fillWidth: true
                text: aiController.busy ? qsTr("AI 正在处理…")
                    : aiController.activeVehicleAvailable ? aiController.activeVehicleStatusText : qsTr("未连接飞机")
                color: !aiController.activeVehicleAvailable || aiController.activeVehicleSupported
                    ? qgcPal.text : qgcPal.warningText
                textFormat: Text.PlainText
                elide: Text.ElideRight
            }
            QGCButton {
                id: moreButton
                objectName: "aiMoreButton"
                text: qsTr("更多")
                onClicked: moreMenu.open()
                Menu {
                    id: moreMenu
                    objectName: "aiMoreMenu"
                    popupType: Popup.Item
                    implicitWidth: ScreenTools.defaultFontPixelWidth * 40
                    x: moreButton.width - width
                    y: moreButton.height
                    palette.text: qgcPal.text
                    palette.windowText: qgcPal.text
                    palette.highlight: qgcPal.buttonHighlight
                    palette.highlightedText: qgcPal.buttonHighlightText
                    background: Rectangle {
                        color: qgcPal.windowShade
                        border.color: qgcPal.buttonBorder
                        radius: 3
                    }
                    MenuItem {
                        objectName: "aiSettingsButton"
                        text: qsTr("模型设置")
                        enabled: !aiController.busy
                        onTriggered: {
                            moreMenu.close()
                            mainWindow.showSettingsTool(qsTranslate("AIDiagnosticPage", "AI Assistant"))
                        }
                    }
                    MenuItem {
                        text: qsTr("飞行关注与解释设置")
                        onTriggered: taskDetails.openSection("flight")
                    }
                    MenuItem {
                        objectName: "aiOpenLogReportButton"
                        text: qsTr("ULog 日志与报告")
                        onTriggered: taskDetails.openSection("report")
                    }
                    MenuItem {
                        text: qsTr("自动生成飞后报告")
                        checkable: true
                        checked: QGroundControl.flightTaskService.logAnalysis.enabled
                        onTriggered: QGroundControl.flightTaskService.logAnalysis.enabled = checked
                    }
                    MenuItem {
                        text: qsTr("附加 Console 证据")
                        enabled: !aiController.busy
                        onTriggered: evidenceDialog.open()
                    }
                    MenuItem {
                        text: qsTr("清空对话")
                        enabled: pageRoot._transcriptStarted && !aiController.busy
                        onTriggered: aiController.clearConversation()
                    }
                    MenuItem {
                        readonly property var session: QGroundControl.flightTaskService.sessions.currentSession
                        visible: !!session.observing && session.state === "observation_interrupted"
                        height: visible ? implicitHeight : 0
                        text: qsTr("结束观察（不停止飞机）")
                        onTriggered: QGroundControl.flightTaskService.sessions.endObservation(session.flightId)
                    }
                }
            }
        }

        AICurrentTaskCard {
            objectName: "aiCurrentTaskCard"
            Layout.fillWidth: true
            onPreviewRequested: QGroundControl.missionPlanningService.requestPreview()
            onDetailsRequested: section => taskDetails.openSection(section)
            onTakeoffRequested: requestId => QGroundControl.flightTaskService.confirmMissionExecution(requestId)
            onCancelRequested: requestId => QGroundControl.flightTaskService.cancelMissionExecution(requestId)
            onRetryReportRequested: QGroundControl.flightTaskService.logAnalysis.retry()
        }

        QGCLabel {
            Layout.fillWidth: true
            visible: !aiController.configured
            text: qsTr("尚未配置 AI，请在“更多 → 模型设置”中配置。")
            color: qgcPal.warningText
            wrapMode: Text.WordWrap
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: consoleEvidence.text.length > 0
            text: qsTr("已附加 Console 证据，可在“更多”中修改或移除。")
            font.pointSize: ScreenTools.smallFontPointSize
            wrapMode: Text.WordWrap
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
            objectName:        "aiConversationArea"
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
                placeholderText:        qsTr("描述航线或询问飞机状态…")
                placeholderTextColor:   Qt.rgba(qgcPal.text.r, qgcPal.text.g, qgcPal.text.b, 0.6)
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


    // Details live in an overlay so long route facts and reports cannot crowd out the conversation.
    Popup {
        id: taskDetails
        objectName: "aiTaskDetailsPopup"
        property string section: "mission"
        parent: Overlay.overlay
        width: Math.max(0, Math.min(ScreenTools.defaultFontPixelWidth * 76,
            (parent ? parent.width : root.width) - ScreenTools.defaultFontPixelWidth * 2))
        height: Math.max(0, Math.min(detailsHeader.implicitHeight + detailsTabs.implicitHeight
            + detailsContent.implicitHeight + padding * 2 + detailsColumn.spacing * 2,
            ScreenTools.defaultFontPixelHeight * 34,
            (parent ? parent.height : root.height) - ScreenTools.defaultFontPixelHeight * 2))
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        modal: true
        focus: true
        padding: ScreenTools.defaultFontPixelHeight * 0.5
        background: Rectangle { color: qgcPal.window; border.color: qgcPal.buttonBorder; radius: 3 }

        /** @brief Open one details section without changing the aircraft or chat. @param value Section key. */
        function openSection(value) {
            if (["mission", "flight", "report"].indexOf(value) < 0) {
                return
            }
            moreMenu.close()
            section = value
            detailsScroll.contentY = 0
            open()
        }

        contentItem: ColumnLayout {
            id: detailsColumn
            spacing: ScreenTools.defaultFontPixelHeight * 0.5
            RowLayout {
                id: detailsHeader
                Layout.fillWidth: true
                QGCLabel { text: qsTr("任务详情"); font.bold: true; Layout.fillWidth: true }
                QGCButton { text: qsTr("关闭"); onClicked: taskDetails.close() }
            }
            Flow {
                id: detailsTabs
                Layout.fillWidth: true
                Layout.preferredHeight: childrenRect.height
                spacing: ScreenTools.defaultFontPixelWidth
                QGCButton {
                    text: qsTr("航线与设置")
                    enabled: taskDetails.section !== "mission"
                    onClicked: taskDetails.openSection("mission")
                }
                QGCButton {
                    text: qsTr("飞行跟进")
                    enabled: taskDetails.section !== "flight"
                    onClicked: taskDetails.openSection("flight")
                }
                QGCButton {
                    text: qsTr("ULog 报告")
                    enabled: taskDetails.section !== "report"
                    onClicked: taskDetails.openSection("report")
                }
            }
            QGCFlickable {
                id: detailsScroll
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: detailsContent.implicitHeight
                clip: true
                ColumnLayout {
                    id: detailsContent
                    width: parent.width
                    spacing: ScreenTools.defaultFontPixelHeight * 0.5
                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: taskDetails.section === "mission"
                        QGCLabel {
                            Layout.fillWidth: true
                            visible: !!root.localDraft.draftId
                            text: root.localDraft.summaryText || ""
                            textFormat: Text.PlainText
                            wrapMode: Text.WrapAnywhere
                        }
                        MissionReturnPanel { objectName: "aiMissionReturnPanel"; Layout.fillWidth: true }
                        MissionUploadPanel { objectName: "aiMissionUploadPanel"; Layout.fillWidth: true }
                        AIMissionPanel {
                            objectName: "aiMissionPanel"
                            Layout.fillWidth: true
                            showActions: false
                        }
                    }
                    AIFlightFollowupPanel {
                        objectName: "aiFlightFollowupPanel"
                        Layout.fillWidth: true
                        visible: taskDetails.section === "flight"
                    }
                    AIFlightLogAnalysisPanel {
                        objectName: "aiFlightLogAnalysisPanel"
                        Layout.fillWidth: true
                        visible: taskDetails.section === "report"
                        showPreferences: false
                    }
                }
            }
        }
    }

    Popup {
        id: evidenceDialog
        objectName: "aiConsoleEvidencePopup"
        parent: Overlay.overlay
        width: Math.max(0, Math.min(ScreenTools.defaultFontPixelWidth * 70,
            (parent ? parent.width : root.width) - ScreenTools.defaultFontPixelWidth * 2))
        height: Math.max(0, Math.min(ScreenTools.defaultFontPixelHeight * 25,
            (parent ? parent.height : root.height) - ScreenTools.defaultFontPixelHeight * 2))
        x: parent ? (parent.width - width) / 2 : 0
        y: parent ? (parent.height - height) / 2 : 0
        modal: true
        focus: true
        padding: ScreenTools.defaultFontPixelHeight * 0.5
        background: Rectangle { color: qgcPal.window; border.color: qgcPal.buttonBorder; radius: 3 }
        onAboutToShow: moreMenu.close()
        contentItem: ColumnLayout {
            QGCLabel { text: qsTr("附加 Console 证据"); font.bold: true }
            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("仅发送主动粘贴的内容，请先移除密钥和无关信息；超过 12000 字符时仅发送末尾部分。")
                wrapMode: Text.WordWrap
            }
            ScrollView {
                Layout.fillWidth: true
                Layout.fillHeight: true
                TextArea {
                    id: consoleEvidence
                    enabled: !aiController.busy
                    placeholderText: qsTr("粘贴 PX4 Console 输出…")
                    textFormat: TextEdit.PlainText
                    wrapMode: TextEdit.Wrap
                    selectByMouse: true
                    color: qgcPal.text
                    font.family: ScreenTools.fixedFontFamily
                }
            }
            QGCLabel { text: qsTr("%1 字符").arg(consoleEvidence.text.length) }
            RowLayout {
                Layout.fillWidth: true
                QGCButton { text: qsTr("移除附件"); onClicked: consoleEvidence.text = "" }
                Item { Layout.fillWidth: true }
                QGCButton { text: qsTr("完成"); onClicked: evidenceDialog.close() }
            }
        }
    }
}
