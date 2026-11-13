/**
 * @file AIFlightLogAnalysisPanel.qml
 * @brief ULog analysis results and import actions with optional preference controls.
 * @author Codex (compact UI update)
 * @date 2026-11-13 (compact UI update)
 * @ingroup AnalyzeView
 */
import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Rectangle {
    id: root
    property var service: QGroundControl.flightTaskService.logAnalysis
    readonly property var result: service.current
    readonly property string pipelineState: result.state || "idle"
    readonly property bool busy: ["waiting_log", "listing", "downloading", "starting_backend", "analyzing", "ai_running"].indexOf(pipelineState) >= 0
    property bool expanded: true
    property bool showPreferences: true
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.window
    border.color: pipelineState === "error" ? panelPalette.warningText : panelPalette.text
    border.width: 1
    radius: 3
    QGCPalette { id: panelPalette }

    FileDialog {
        id: logDialog
        title: qsTr("选择 PX4 ULog 飞行日志")
        nameFilters: ["PX4 ULog (*.ulg)"]
        onAccepted: root.service.analyzeLocalFile(selectedFile)
    }

    ColumnLayout {
        id: content
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75
        spacing: ScreenTools.defaultFontPixelHeight * 0.35

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("飞后日志与 AI 报告")
            font.bold: true
        }
        QGCCheckBox {
            visible: root.showPreferences
            text: qsTr("自动生成飞后报告")
            checked: root.service.enabled
            onClicked: root.service.enabled = checked
        }
        QGCLabel {
            Layout.fillWidth: true
            text: root.result.statusText || qsTr("从 AI 确认执行的任务结束后自动分析，也可导入已下载的 .ulg。数值与图表在本机处理，数值证据发送至你配置的 AI 服务。")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: root.pipelineState === "error" ? panelPalette.warningText : panelPalette.text
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.result.flightId
            text: qsTr("飞行 ID：%1").arg(root.result.flightId || "")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            font.pointSize: ScreenTools.smallFontPointSize
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: (root.result.queuedCount || 0) > 0
            text: qsTr("另有 %1 次飞行等待分析。").arg(root.result.queuedCount || 0)
            wrapMode: Text.WordWrap
        }
        BusyIndicator { running: root.busy; visible: running; Layout.preferredHeight: ScreenTools.defaultFontPixelHeight * 2 }
        ColumnLayout {
            Layout.fillWidth: true
            visible: root.pipelineState === "needs_selection"
            QGCLabel {
                Layout.fillWidth: true
                text: qsTr("日志关联不明确，选择对应的编号和时间后继续：")
                wrapMode: Text.WordWrap
            }
            Repeater {
                model: root.pipelineState === "needs_selection" ? (root.result.candidates || []) : []
                delegate: QGCButton {
                    required property var modelData
                    Layout.fillWidth: true
                    text: qsTr("日志 %1 · %2 · %3 KB").arg(modelData.id).arg(modelData.timeUtc || "—").arg(Math.round(modelData.size / 1024))
                    onClicked: root.service.chooseLog(modelData.id)
                }
            }
        }
        Flow {
            Layout.fillWidth: true
            spacing: ScreenTools.defaultFontPixelWidth
            QGCButton {
                text: qsTr("导入 .ulg")
                enabled: !root.busy
                onClicked: logDialog.open()
            }
            QGCButton {
                visible: root.pipelineState === "error" || root.pipelineState === "needs_selection"
                text: root.result.analysisReady ? qsTr("重试 AI 报告") : qsTr("重新匹配 / 重试")
                onClicked: root.service.retry()
            }
            QGCButton {
                visible: !!root.result.flightReviewUrl
                text: qsTr("查看 Flight Review")
                onClicked: Qt.openUrlExternally(root.result.flightReviewUrl)
            }
            QGCButton {
                visible: !!root.result.directoryUrl
                text: qsTr("打开报告文件夹")
                onClicked: Qt.openUrlExternally(root.result.directoryUrl)
            }
            QGCButton {
                visible: !!root.result.analysisFileUrl
                text: qsTr("查看数值 JSON")
                onClicked: Qt.openUrlExternally(root.result.analysisFileUrl)
            }
        }
        QGCButton {
            visible: !!root.result.reportText
            text: root.expanded ? qsTr("收起 AI 报告") : qsTr("展开 AI 报告")
            onClicked: root.expanded = !root.expanded
        }
        QGCLabel {
            objectName: "postflightAIReport"
            Layout.fillWidth: true
            visible: root.expanded && !!root.result.reportText
            text: root.result.reportText || ""
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
        Repeater {
            model: root.expanded ? (root.result.charts || []) : []
            delegate: QGCButton {
                required property var modelData
                text: qsTr("打开图表：%1").arg(modelData.name)
                onClicked: Qt.openUrlExternally(modelData.url)
            }
        }
    }
}
