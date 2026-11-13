/**
 * @file AIFlightFollowupPanel.qml
 * @brief Visible observation preferences and evidence-bound flight follow-up.
 * @author Codex
 * @date 2026-11-13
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
    property var followupService: taskService.followup
    readonly property var followup: followupService.current
    readonly property var events: followup.events || []
    readonly property var explanations: followup.explanations || []
    readonly property var topicLabels: ({ battery: qsTr("电池"), gps: qsTr("GPS"),
                                        route: qsTr("航线 / 航向"), attitude: qsTr("姿态") })
    property bool settingsExpanded: false

    function topicText(topics) {
        return (topics || []).map(function(topic) { return root.topicLabels[topic] || topic }).join("、")
            || qsTr("未选择额外关注点")
    }

    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.window
    border.color: panelPalette.text
    border.width: 1
    radius: 3

    QGCPalette { id: panelPalette }

    ColumnLayout {
        id: content
        objectName: "followupContent"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: ScreenTools.defaultFontPixelWidth * 0.75
        spacing: ScreenTools.defaultFontPixelHeight * 0.3

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("飞行跟进")
            font.bold: true
        }
        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("待起飞 / 下次关注：%1").arg(root.topicText(root.taskService.monitoringTopics))
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
        QGCButton {
            text: root.settingsExpanded ? qsTr("收起关注点") : qsTr("调整关注点")
            onClicked: root.settingsExpanded = !root.settingsExpanded
        }
        QGCCheckBox {
            text: qsTr("实时 AI 事件解释")
            checked: root.followupService.aiEnabled
            onClicked: root.followupService.aiEnabled = checked
        }
        GridLayout {
            visible: root.settingsExpanded
            Layout.fillWidth: true
            columns: 2
            Repeater {
                model: ["battery", "gps", "route", "attitude"]
                delegate: QGCCheckBox {
                    required property string modelData
                    text: root.topicLabels[modelData]
                    checked: root.taskService.monitoringTopics.indexOf(modelData) >= 0
                    onClicked: {
                        let topics = root.taskService.monitoringTopics.slice()
                        const index = topics.indexOf(modelData)
                        if (checked && index < 0) {
                            topics.push(modelData)
                        } else if (!checked && index >= 0) {
                            topics.splice(index, 1)
                        }
                        root.taskService.setFlightMonitoring(topics)
                    }
                }
            }
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: root.settingsExpanded
            text: qsTr("开始飞行后，本次关注点固定；之后的调整用于下次飞行。飞控告警始终独立显示。")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            font.pointSize: ScreenTools.smallFontPointSize
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.followup.flightId
            text: qsTr("飞行 %1 · 飞机 %2\n本次关注：%3")
                .arg(root.followup.flightId || "—").arg(root.followup.vehicleId === undefined ? "—"
                    : root.followup.vehicleId).arg(root.topicText(root.followup.monitoringTopics))
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
        QGCLabel {
            Layout.fillWidth: true
            readonly property var states: ({
                waiting_events: qsTr("等待新事件"), explaining: qsTr("AI 正在解释已收到的事件"),
                unconfigured: qsTr("AI 未配置；继续本地记录"), error: qsTr("AI 解释失败；继续本地记录"),
                limit_reached: qsTr("本次 AI 解释次数已达上限；继续本地记录"),
                paused: qsTr("AI 解释已暂停；继续本地记录"),
                ended: qsTr("观察已结束；飞后分析请看日志报告")
            })
            text: states[root.followup.aiState] || qsTr("人工起飞后，开始记录实际飞行事件。")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
        QGCLabel {
            id: latestEvent
            objectName: "followupLatestEvent"
            Layout.fillWidth: true
            visible: root.events.length > 0
            text: root.events.slice(-3).map(function(event) {
                return (event.atUtc || "") + " · " + (event.source || "") + "\n" + (event.text || "")
            }).join("\n\n")
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: root.explanations.length > 0
            text: root.explanations.length > 0
                ? qsTr("AI 事件解释（%1）\n%2").arg(root.explanations[root.explanations.length - 1].atUtc)
                    .arg(root.explanations[root.explanations.length - 1].text) : ""
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.followup.error
            text: root.followup.error || ""
            color: panelPalette.warningText
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
        }
        QGCLabel {
            Layout.fillWidth: true
            text: root.followup.limitations || qsTr("实时跟进解释状态和告警；精确偏差由飞后 ULog 提供数值依据。")
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            font.pointSize: ScreenTools.smallFontPointSize
        }
    }
}
