/**
 * @file MissionReturnPanel.qml
 * @brief Native human confirmation for a return-height requirement, separate from mission upload.
 * @author Codex
 * @date 2026-11-12
 * @ingroup QmlControls
 */
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QGroundControl
import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Rectangle {
    id: root
    property var service: QGroundControl.missionPlanningService
    property bool canPrepare: true
    property string feedback: ""
    readonly property var draft: service ? service.draft : ({})
    readonly property var operation: service ? service.returnSettingState : ({})
    readonly property var settings: service ? service.returnSettings : ({})
    readonly property bool hasRequirement: !!draft.mission
        && draft.mission.requested_return_altitude_m !== undefined
    readonly property bool isBusy: ["checking", "writing", "awaiting_readback", "reading_back"]
        .indexOf(operation.state) >= 0
    visible: hasRequirement || !!operation.operationId
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.windowShade
    border.color: operation.verified ? panelPalette.colorGreen : panelPalette.warningText
    radius: 3

    QGCPalette { id: panelPalette }

    function prepareSetting() {
        const proposal = service.prepareReturnSetting(draft.draftId, draft.revision)
        if (!proposal.ok) {
            feedback = proposal.statusText || qsTr("无法准备返航设置，请重新核对。")
            return
        }
        feedback = ""
        confirmationDialog.createObject(mainWindow, { proposal: proposal }).open()
    }

    ColumnLayout {
        id: content
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: ScreenTools.defaultFontPixelHeight * 0.5
        spacing: ScreenTools.defaultFontPixelHeight * 0.25
        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("返航高度设置 · 与航线上传分别核实")
            font.bold: true
            wrapMode: Text.Wrap
        }
        QGCLabel {
            Layout.fillWidth: true
            text: root.hasRequirement
                ? qsTr("本草稿要求：%1 米（返航目标上方的默认最低高度）")
                    .arg(root.draft.mission.requested_return_altitude_m)
                : qsTr("当前没有待设置的草稿。此前参数写入的结果保留如下。")
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        QGCLabel {
            objectName: "missionReturnStatus"
            Layout.fillWidth: true
            text: root.feedback || root.operation.statusText || qsTr("返航高度要求待核实，请先人工确认设置。")
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: !!root.operation.operationId
            text: qsTr("参数写入：%1 / 飞控应答：%2 / 回读核实：%3")
                .arg(root.operation.writeAttempted ? qsTr("已发送") : qsTr("未发送"))
                .arg(root.operation.writeAcknowledged ? qsTr("已收到") : qsTr("未确认"))
                .arg(root.operation.verified ? qsTr("已通过") : qsTr("未通过"))
            wrapMode: Text.Wrap
        }
        QGCButton {
            objectName: "prepareReturnSettingButton"
            Layout.fillWidth: true
            visible: root.hasRequirement
            text: root.draft.hasUnappliedRequirements ? qsTr("核对并设置返航高度") : qsTr("重新核对返航设置")
            enabled: root.canPrepare && !root.isBusy && !!root.settings.available
            onClicked: root.prepareSetting()
        }
        QGCLabel {
            Layout.fillWidth: true
            visible: root.hasRequirement && !root.settings.available
            text: qsTr("连接 PX4 多旋翼并等待参数同步后，可核实此要求；当前仍可预览草稿。")
            wrapMode: Text.Wrap
        }
    }

    Component {
        id: confirmationDialog
        QGCPopupDialog {
            property var proposal
            objectName: "missionReturnConfirmationDialog"
            title: qsTr("确认返航高度设置")
            buttons: Dialog.Apply | Dialog.Cancel
            onAccepted: {
                const result = root.service.confirmReturnSetting(proposal.confirmationId)
                root.feedback = result.ok ? "" : result.statusText
            }
            onRejected: root.service.dismissReturnSetting(proposal.confirmationId)
            ColumnLayout {
                width: ScreenTools.defaultFontPixelWidth * 65
                spacing: ScreenTools.defaultFontPixelHeight * 0.5
                QGCLabel {
                    Layout.fillWidth: true
                    text: qsTr("飞机 %1 · 草稿版本 %2\nRTL_RETURN_ALT：当前 %3 米 → 要求 %4 米")
                        .arg(proposal.operation.vehicleId).arg(proposal.operation.revision)
                        .arg(proposal.operation.previousValue).arg(proposal.operation.requestedValue)
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    font.bold: true
                }
                QGCLabel {
                    Layout.fillWidth: true
                    text: proposal.operation.writeRequired
                        ? qsTr("确认后先读取当前配置，再写入高度并回读核实。参数将保留在飞机上，影响之后的返航。")
                        : qsTr("当前高度已一致，确认后只重新读取核对，不重复写入参数。")
                    wrapMode: Text.Wrap
                }
                QGCLabel {
                    Layout.fillWidth: true
                    text: proposal.settings.summaryText || ""
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }
                QGCLabel {
                    Layout.fillWidth: true
                    text: (proposal.settings.caveats || []).join("\n")
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                }
                QGCLabel {
                    Layout.fillWidth: true
                    text: qsTr("只修改 RTL_RETURN_ALT。航线上传和起飞仍需各自确认；已写入设置不会因后续上传失败自动回滚。")
                    wrapMode: Text.Wrap
                }
            }
        }
    }
}
