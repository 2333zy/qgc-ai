/**
 * @file MissionDraftPanel.qml
 * @brief Edit isolated drafts and request separate native application or upload confirmation.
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
    objectName: "missionDraftPanel"
    color: palette.window

    property var service: QGroundControl.missionPlanningService
    property var planController
    property bool hasPendingEdits: false
    property string feedback: ""
    property int nextPointNumber: 1
    property string loadedDraftId: ""
    property int loadedRevision: 0
    property bool hasExternalChanges: false
    property bool isPublishingDraft: false
    readonly property var currentDraft: service ? service.draft : ({})
    readonly property bool hasDraft: !!service && service.hasDraft
    readonly property real margin: ScreenTools.defaultFontPixelHeight * 0.5

    signal previewRequested()
    signal applyRequested(string draftId, int revision)
    signal uploadRequested(string draftId, int revision)
    signal closeRequested()

    function numberFromText(value) {
        return value.trim().length ? Number(value) : NaN
    }

    function markModified() {
        hasPendingEdits = true
        feedback = hasDraft ? qsTr("输入已修改，请重新生成预览后应用。") : ""
    }

    function addPoint() {
        const pointNumber = nextPointNumber++
        pointModel.append({ pointId: "wp-" + pointNumber, pointName: String(pointNumber),
                            latitudeText: "", longitudeText: "", altitudeText: "" })
        markModified()
    }

    function copyOrigin(coordinate) {
        if (!coordinate || !coordinate.isValid || !isFinite(coordinate.altitude)) {
            feedback = qsTr("起点经纬度或海拔不可用，请填写有效起点。")
            return
        }
        originLatitude.text = coordinate.latitude.toFixed(8)
        originLongitude.text = coordinate.longitude.toFixed(8)
        originAltitude.text = coordinate.altitude.toFixed(2)
        markModified()
    }

    function loadDraft() {
        const latest = service ? service.draft : ({})
        if (!latest.draftId) {
            return
        }
        const mission = latest.mission
        const origin = mission.origin_coordinate
        originLatitude.text = String(origin.latitude)
        originLongitude.text = String(origin.longitude)
        originAltitude.text = String(origin.altitude_amsl_m)
        takeoffAltitude.text = String(mission.takeoff_altitude_m)
        defaultAltitude.text = String(mission.default_altitude_m)
        missionSpeed.text = String(mission.mission_speed_m_s)
        endAction.currentIndex = mission.end_action === "land" ? 1 : 0
        landingAltitude.text = mission.landing_altitude_m === undefined ? "0" : String(mission.landing_altitude_m)
        returnAltitude.text = mission.requested_return_altitude_m === undefined
                ? "" : String(mission.requested_return_altitude_m)
        pointModel.clear()
        for (let i = 0; i < mission.waypoints.length; ++i) {
            const point = mission.waypoints[i]
            pointModel.append({ pointId: point.id, pointName: point.name,
                                latitudeText: String(point.latitude), longitudeText: String(point.longitude),
                                altitudeText: Math.abs(point.altitude_m - mission.default_altitude_m) < 0.000001
                                        ? "" : String(point.altitude_m) })
        }
        // Newly added UI identities must not collide with preserved waypoint identities.
        nextPointNumber = 1
        for (let i = 0; i < pointModel.count; ++i) {
            const match = /^wp-(\d+)$/.exec(pointModel.get(i).pointId)
            if (match) {
                nextPointNumber = Math.max(nextPointNumber, Number(match[1]) + 1)
            }
        }
        loadedDraftId = latest.draftId
        loadedRevision = latest.revision
        hasExternalChanges = false
        hasPendingEdits = false
    }

    function synchronizeDraft() {
        if (isPublishingDraft) {
            return
        }
        const latest = service ? service.draft : ({})
        if (!latest.draftId) {
            loadedDraftId = ""
            loadedRevision = 0
            hasExternalChanges = false
            return
        }
        if (!hasPendingEdits) {
            loadDraft()
            feedback = qsTr("已载入最新草稿，请核对地图与任务详情。")
        } else if (loadedDraftId !== latest.draftId || loadedRevision !== latest.revision) {
            hasExternalChanges = true
            feedback = qsTr("AI 或其他界面已更新草稿。手工输入已保留；请先载入最新草稿再继续编辑。")
        }
    }

    function inputRequest() {
        const points = []
        for (let i = 0; i < pointModel.count; ++i) {
            const row = pointModel.get(i)
            const point = { id: row.pointId, name: row.pointName,
                            latitude: numberFromText(row.latitudeText),
                            longitude: numberFromText(row.longitudeText) }
            if (row.altitudeText.trim().length) {
                point.altitude_m = numberFromText(row.altitudeText)
            }
            points.push(point)
        }
        const request = {
            coordinate_frame: "WGS84", altitude_reference: "relative_home", origin: "explicit",
            origin_coordinate: { latitude: numberFromText(originLatitude.text),
                                 longitude: numberFromText(originLongitude.text),
                                 altitude_amsl_m: numberFromText(originAltitude.text) },
            takeoff_altitude_m: numberFromText(takeoffAltitude.text),
            default_altitude_m: numberFromText(defaultAltitude.text),
            mission_speed_m_s: numberFromText(missionSpeed.text),
            waypoints: points, end_action: endAction.currentIndex === 1 ? "land" : "return_to_launch"
        }
        if (endAction.currentIndex === 1) {
            request.landing_altitude_m = numberFromText(landingAltitude.text)
        } else if (returnAltitude.text.trim().length) {
            request.requested_return_altitude_m = numberFromText(returnAltitude.text)
        }
        return request
    }

    function generateDraft() {
        if (!service) {
            return
        }
        if (hasExternalChanges) {
            feedback = qsTr("草稿版本已更新。请先载入最新草稿，避免用旧输入覆盖新版本。")
            return
        }
        isPublishingDraft = true
        const result = hasDraft
                ? service.replaceDraft(loadedDraftId, loadedRevision, inputRequest())
                : service.createDraft(inputRequest())
        isPublishingDraft = false
        if (!result.ok) {
            hasPendingEdits = true
            const messages = [qsTr("本次输入无效，原计划和上一份有效草稿保持不变。")]
            for (let i = 0; i < result.errors.length; ++i) {
                messages.push(result.errors[i].field + ": " + result.errors[i].message)
            }
            feedback = messages.join("\n")
            return
        }
        loadDraft()
        feedback = qsTr("草稿已生成，请核对地图与任务详情。")
        previewRequested()
    }

    function discardDraft() {
        if (!hasDraft) {
            return
        }
        const result = service.cancelDraft(currentDraft.draftId, currentDraft.revision)
        if (result.ok) {
            feedback = qsTr("草稿已取消，原计划保持不变。")
            hasPendingEdits = true
        }
    }

    Component.onCompleted: {
        if (hasDraft) {
            loadDraft()
        } else {
            addPoint()
            hasPendingEdits = false
        }
    }

    Connections {
        target: root.service
        function onDraftChanged() {
            root.synchronizeDraft()
        }
    }

    QGCPalette { id: palette; colorGroupEnabled: root.enabled }
    ListModel { id: pointModel }

    QGCFlickable {
        objectName: "missionDraftInputScroll"
        indicatorColor: palette.text
        anchors.fill: parent
        anchors.margins: root.margin
        contentHeight: content.implicitHeight
        contentWidth: width

        ColumnLayout {
            id: content
            width: parent.width
            spacing: root.margin

            RowLayout {
                Layout.fillWidth: true
                QGCLabel { text: qsTr("本地航线草稿"); Layout.fillWidth: true }
                QGCButton { text: qsTr("收起"); onClicked: root.closeRequested() }
            }
            QGCLabel {
                Layout.fillWidth: true
                visible: root.hasExternalChanges
                text: qsTr("已有更新；表单保留了您的未保存输入。请先载入最新草稿。")
                color: palette.warningText
                wrapMode: Text.WordWrap
            }
            QGCButton {
                objectName: "loadLatestMissionDraftButton"
                text: qsTr("载入最新草稿（替换表单输入）")
                Layout.fillWidth: true
                visible: root.hasExternalChanges
                onClicked: {
                    root.loadDraft()
                    root.feedback = qsTr("已载入最新版本，可继续修改。")
                }
            }
            QGCLabel {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("填写 WGS84 坐标。高度相对 Home（米），速度为米/秒。应用后可继续拖动编辑航点。")
            }
            QGCLabel { text: qsTr("起飞点 / 规划 Home") }
            ColumnLayout {
                Layout.fillWidth: true
                QGCButton {
                    text: qsTr("读取规划起点")
                    Layout.fillWidth: true
                    enabled: !!root.planController
                    onClicked: root.copyOrigin(root.planController.missionController.plannedHomePosition)
                }
                QGCButton {
                    text: qsTr("读取飞机 Home")
                    Layout.fillWidth: true
                    enabled: !!QGroundControl.multiVehicleManager.activeVehicle
                    onClicked: root.copyOrigin(QGroundControl.multiVehicleManager.activeVehicle.homePosition)
                }
            }
            QGCTextField {
                id: originLatitude
                objectName: "draftOriginLatitude"
                Layout.fillWidth: true
                placeholderText: qsTr("起点纬度（度）")
                onTextEdited: root.markModified()
            }
            QGCTextField {
                id: originLongitude
                objectName: "draftOriginLongitude"
                Layout.fillWidth: true
                placeholderText: qsTr("起点经度（度）")
                onTextEdited: root.markModified()
            }
            QGCTextField {
                id: originAltitude
                objectName: "draftOriginAltitude"
                Layout.fillWidth: true
                placeholderText: qsTr("起点海拔（米，AMSL）")
                onTextEdited: root.markModified()
            }
            GridLayout {
                Layout.fillWidth: true
                columns: 2
                QGCLabel { text: qsTr("起飞高度（米）") }
                QGCTextField {
                    id: takeoffAltitude
                    objectName: "draftTakeoffAltitude"
                    Layout.fillWidth: true
                    text: "30"
                    onTextEdited: root.markModified()
                }
                QGCLabel { text: qsTr("统一高度（米）") }
                QGCTextField {
                    id: defaultAltitude
                    objectName: "draftDefaultAltitude"
                    Layout.fillWidth: true
                    text: "30"
                    onTextEdited: root.markModified()
                }
                QGCLabel { text: qsTr("任务速度（米/秒）") }
                QGCTextField {
                    id: missionSpeed
                    objectName: "draftMissionSpeed"
                    Layout.fillWidth: true
                    text: "5"
                    onTextEdited: root.markModified()
                }
            }
            QGCLabel { text: qsTr("按顺序经过以下航点") }
            Repeater {
                model: pointModel
                delegate: ColumnLayout {
                    required property int index
                    required property string pointName
                    required property string latitudeText
                    required property string longitudeText
                    required property string altitudeText
                    Layout.fillWidth: true
                    RowLayout {
                        QGCLabel { text: qsTr("%1.").arg(index + 1) }
                        QGCTextField {
                            objectName: "draftWaypointName-" + index
                            Layout.fillWidth: true
                            text: pointName
                            placeholderText: qsTr("航点名称")
                            onTextEdited: { pointModel.setProperty(index, "pointName", text); root.markModified() }
                        }
                        QGCButton {
                            text: qsTr("删除")
                            onClicked: { pointModel.remove(index); root.markModified() }
                        }
                    }
                    QGCTextField {
                        objectName: "draftWaypointLatitude-" + index
                        Layout.fillWidth: true
                        text: latitudeText
                        placeholderText: qsTr("纬度（度）")
                        onTextEdited: { pointModel.setProperty(index, "latitudeText", text); root.markModified() }
                    }
                    QGCTextField {
                        objectName: "draftWaypointLongitude-" + index
                        Layout.fillWidth: true
                        text: longitudeText
                        placeholderText: qsTr("经度（度）")
                        onTextEdited: { pointModel.setProperty(index, "longitudeText", text); root.markModified() }
                    }
                    QGCTextField {
                        objectName: "draftWaypointAltitude-" + index
                        Layout.fillWidth: true
                        text: altitudeText
                        placeholderText: qsTr("高度（米，留空使用统一高度）")
                        onTextEdited: { pointModel.setProperty(index, "altitudeText", text); root.markModified() }
                    }
                }
            }
            QGCButton {
                objectName: "addDraftWaypointButton"
                text: qsTr("增加航点")
                Layout.fillWidth: true
                enabled: pointModel.count < 50
                onClicked: root.addPoint()
            }
            QGCComboBox {
                id: endAction
                objectName: "draftEndAction"
                Layout.fillWidth: true
                model: [qsTr("最后返航（使用飞控返航设置）"), qsTr("在最后一个航点处降落")]
                onActivated: root.markModified()
            }
            QGCTextField {
                id: landingAltitude
                objectName: "draftLandingAltitude"
                Layout.fillWidth: true
                visible: endAction.currentIndex === 1
                text: "0"
                placeholderText: qsTr("降落目标高度（米，相对 Home）")
                onTextEdited: root.markModified()
            }
            QGCTextField {
                id: returnAltitude
                objectName: "draftReturnAltitude"
                Layout.fillWidth: true
                visible: endAction.currentIndex === 0
                placeholderText: qsTr("要求返航高度（米，可选；需人工确认设置）")
                onTextEdited: root.markModified()
            }
            QGCButton {
                objectName: "generateMissionDraftButton"
                text: qsTr("生成 / 更新草稿预览")
                Layout.fillWidth: true
                enabled: !root.hasExternalChanges
                onClicked: root.generateDraft()
            }
            QGCLabel {
                objectName: "draftFeedback"
                Layout.fillWidth: true
                text: root.feedback
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                visible: text.length > 0
            }
            QGCLabel {
                objectName: "draftMissionSummary"
                Layout.fillWidth: true
                visible: root.hasDraft
                text: root.currentDraft.summaryText || ""
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            QGCLabel {
                Layout.fillWidth: true
                visible: root.hasDraft && !!root.currentDraft.hasUnappliedRequirements
                wrapMode: Text.Wrap
                text: qsTr("返航高度要求尚未核实，请先在下方确认设置并等待回读通过。")
            }
            MissionReturnPanel {
                Layout.fillWidth: true
                service: root.service
                canPrepare: !root.hasPendingEdits && !root.hasExternalChanges
            }
            QGCButton {
                objectName: "applyMissionDraftButton"
                Layout.fillWidth: true
                text: qsTr("应用到规划")
                enabled: root.hasDraft && !root.hasPendingEdits && !root.hasExternalChanges
                         && !root.currentDraft.hasUnappliedRequirements
                         && !!root.planController && !root.planController.syncInProgress
                onClicked: root.applyRequested(root.currentDraft.draftId, root.currentDraft.revision)
            }
            QGCButton {
                objectName: "uploadMissionDraftButton"
                Layout.fillWidth: true
                text: qsTr("应用并上传")
                enabled: root.hasDraft && !root.hasPendingEdits && !root.hasExternalChanges
                         && !root.currentDraft.hasUnappliedRequirements
                         && !!root.planController && !root.planController.offline
                         && !root.planController.syncInProgress
                         && ["uploading", "awaiting_readback", "reading_back"].indexOf(
                             root.service.uploadState.state) < 0
                onClicked: root.uploadRequested(root.currentDraft.draftId, root.currentDraft.revision)
            }
            MissionUploadPanel {
                Layout.fillWidth: true
                service: root.service
            }
            QGCButton {
                objectName: "cancelMissionDraftButton"
                Layout.fillWidth: true
                text: qsTr("取消草稿")
                enabled: root.hasDraft && ["uploading", "awaiting_readback", "reading_back"].indexOf(
                             root.service.uploadState.state) < 0
                onClicked: root.discardDraft()
            }
        }
    }
}
