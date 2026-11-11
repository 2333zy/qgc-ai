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
 * @brief Retained AI conversation and application-owned flight task panels.
 * @author Codex (M1 updates)
 * @date 2026-11-11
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

    QGCPalette {
        id: qgcPal
    }

    AIDiagnosticController {
        id: aiController
    }

    ColumnLayout {
        id:      pageRoot
        anchors.fill: parent
        spacing: ScreenTools.defaultFontPixelHeight * 0.5

        readonly property string _initialTranscript: qsTranslate("AIDiagnosticPage", "Ask a diagnostic question about a connected PX4 vehicle, or attach PX4 console evidence for offline read-only analysis.")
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

        Connections {
            target: aiController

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
                AIFlightSessionPanel { Layout.fillWidth: true }
                AIFlightLogAnalysisPanel { Layout.fillWidth: true }
                AIFlightReportPanel { Layout.fillWidth: true }
            }
        }

        QGCLabel {
            Layout.fillWidth: true
            visible:          !aiController.configured
            text: qsTranslate("AIDiagnosticPage", "Say 我要飞当前这条航线 to view local route facts and a Take off button. "
                + "Configure an AI endpoint and model for natural-language explanations and diagnosis.")
            color:            qgcPal.warningText
            wrapMode:         Text.WordWrap
        }

        QGCLabel {
            Layout.fillWidth: true
            visible:          aiController.busy
            text:             aiController.pendingActionAvailable ? qsTranslate("AIDiagnosticPage", "Waiting for tool confirmation…") : qsTranslate("AIDiagnosticPage", "Running read-only diagnosis…")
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
                Layout.preferredHeight: Math.min(ScreenTools.implicitTextFieldHeight * 3,
                                                 Math.max(ScreenTools.implicitTextFieldHeight,
                                                          contentHeight + topPadding + bottomPadding))
                enabled:                !aiController.busy
                placeholderText:        qsTranslate("AIDiagnosticPage", "Ask about PX4 status, or send 执行飞行航线…")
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
                text:      qsTranslate("AIDiagnosticPage", "Ask")
                visible:   !aiController.busy
                enabled: (aiController.configured || aiController.isMissionExecutionRequest(questionInput.text))
                         && questionInput.text.trim().length > 0
                         && (aiController.activeVehicleSupported
                             || (!aiController.activeVehicleAvailable && consoleEvidence.text.trim().length > 0))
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
