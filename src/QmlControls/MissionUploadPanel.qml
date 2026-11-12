/**
 * @file MissionUploadPanel.qml
 * @brief Show upload and aircraft readback evidence separately from takeoff authorization.
 * @author Codex
 * @date 2026-11-12
 * @ingroup QmlControls
 */
import QtQuick
import QtQuick.Layouts
import QGroundControl
import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Rectangle {
    id: root
    property var service: QGroundControl.missionPlanningService
    readonly property var upload: service ? service.uploadState : ({})
    visible: !!upload.uploadId
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: panelPalette.windowShade
    border.color: upload.verified ? panelPalette.colorGreen : panelPalette.warningText
    radius: 3

    QGCPalette { id: panelPalette }

    ColumnLayout {
        id: content
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: ScreenTools.defaultFontPixelHeight * 0.5
        spacing: ScreenTools.defaultFontPixelHeight * 0.25

        QGCLabel {
            Layout.fillWidth: true
            text: qsTr("航线上传 · 飞机 %1 · 草稿版本 %2").arg(root.upload.vehicleId).arg(root.upload.revision)
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font.bold: true
        }
        QGCLabel {
            objectName: "missionUploadStatus"
            Layout.fillWidth: true
            text: root.upload.statusText || ""
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
        QGCLabel {
            objectName: "missionUploadEvidence"
            Layout.fillWidth: true
            text: qsTr("上传应答：%1 / 下载核对：%2\n起飞另需人工授权")
                .arg(root.upload.uploadAcknowledged ? qsTr("已收到") : qsTr("未确认"))
                .arg(root.upload.verified ? qsTr("已通过") : qsTr("未通过"))
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }
}
