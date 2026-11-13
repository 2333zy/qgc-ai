/**
 * @file AICurrentTaskCard.qml
 * @brief Present one task stage without changing mission or flight authorization rules.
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
    property var execution: QGroundControl.flightTaskService.missionExecution
    property var session: QGroundControl.flightTaskService.sessions.currentSession
    property var followup: QGroundControl.flightTaskService.followup.current
    property var draft: QGroundControl.missionPlanningService.draft
    property var upload: QGroundControl.missionPlanningService.uploadState
    property var analysis: QGroundControl.flightTaskService.logAnalysis.current
    readonly property bool isStarting: ["setting_mode", "arming", "waiting_takeoff"].indexOf(execution.state) >= 0
    readonly property bool hasDraft: !!draft.draftId
    readonly property bool hasUpload: !!upload.uploadId
    readonly property bool isUploadForDraft: hasDraft && upload.draftId === draft.draftId
        && upload.revision === draft.revision
    readonly property bool isFlightEnded: !!session.flightId && !session.observing
    readonly property bool isExecutionEnded: isFlightEnded && (execution.flightId === session.flightId
        || !!session.requestId && execution.requestId === session.requestId)
    readonly property bool isUploadConsumed: !!session.flightId && hasUpload
        && (session.missionUpload || {}).uploadId === upload.uploadId
    readonly property bool isReportForSession: !!session.flightId && analysis.flightId === session.flightId
    readonly property bool isImportedReport: (analysis.flightId || "").indexOf("manual-") === 0
    readonly property string phase: {
        if (session.observing) {
            return isStarting ? "execution" : "flight"
        }
        if (execution.requestId && !isExecutionEnded
                && ["reviewing", "awaiting_confirmation"].indexOf(execution.state) >= 0) {
            return "execution"
        }
        if (hasDraft) {
            return isUploadForDraft && !isUploadConsumed ? "upload" : "draft"
        }
        if (execution.requestId && !isExecutionEnded
                && ["blocked", "expired", "invalidated", "failed", "unverified"].indexOf(execution.state) >= 0
                && (!hasUpload || (execution.missionUpload || {}).uploadId === upload.uploadId)) {
            return "execution"
        }
        // The completed flight owns its upload even if a later disconnect invalidates that old verification.
        if (hasUpload && !isUploadConsumed) {
            return "upload"
        }
        if (analysis.flightId) {
            return "report"
        }
        return isFlightEnded ? "ended" : "idle"
    }
    readonly property bool canTakeoff: phase === "execution" && execution.state === "awaiting_confirmation"
        && !execution.awaitingExplanation && !!execution.requestId
    readonly property string detailSection: phase === "flight" ? "flight"
        : (phase === "report" || phase === "ended") ? "report" : "mission"
    readonly property string title: {
        if (phase === "draft") {
            return qsTr("航线草稿 · 尚未上传")
        }
        if (phase === "upload") {
            return upload.verified ? qsTr("航线上传已核实") : qsTr("航线上传")
        }
        if (phase === "execution") {
            return canTakeoff ? qsTr("等待你确认起飞") : qsTr("任务准备")
        }
        if (phase === "flight") {
            return session.state === "observation_interrupted" ? qsTr("飞行观察中断") : qsTr("飞行跟进")
        }
        if (phase === "report") {
            return isImportedReport ? qsTr("导入日志 · AI 报告")
                : isReportForSession ? qsTr("本次飞后日志与 AI 报告") : qsTr("其他飞行 · 日志与 AI 报告")
        }
        return qsTr("本次飞行观察已结束")
    }
    readonly property string summary: {
        if (phase === "draft") {
            const mission = draft.mission || {}
            let text = qsTr("%1 个航点 · 默认相对 Home 高度 %2 m · 任务速度 %3 m/s")
                .arg((mission.waypoints || []).length).arg(mission.default_altitude_m).arg(mission.mission_speed_m_s)
            if (mission.requested_return_altitude_m !== undefined) {
                text += qsTr("\n返航要求 %1 m · %2").arg(mission.requested_return_altitude_m)
                    .arg(draft.hasUnappliedRequirements ? qsTr("待核实") : qsTr("已核实"))
            }
            return text
        }
        if (phase === "execution") {
            return execution.awaitingExplanation ? qsTr("正在核对飞控许可并准备任务说明…")
                : (execution.missionPlan || {}).summaryText || execution.statusText || ""
        }
        if (phase === "upload") {
            return upload.statusText || ""
        }
        if (phase === "flight") {
            const events = followup.flightId === session.flightId ? (followup.events || []) : []
            const event = events.length ? events[events.length - 1] : null
            return (session.statusText || "") + (event ? "\n" + event.text : "")
        }
        if (phase === "report") {
            return analysis.statusText || ""
        }
        return session.statusText || ""
    }
    readonly property string notice: {
        if (phase === "execution") {
            const reasons = execution.reasons || []
            const unknowns = (execution.missionPlan || {}).unknowns || []
            return reasons.length ? reasons.join("\n")
                : unknowns.length ? qsTr("有 %1 项任务信息尚不明确，请查看详情。").arg(unknowns.length) : ""
        }
        if (phase === "flight") {
            if (session.hadObservationGap) {
                return qsTr("观察存在缺口，无法确认缺口期间的飞行状态。")
            }
            if (followup.flightId === session.flightId) {
                if (followup.error) {
                    return qsTr("AI 解释失败；本地记录继续。")
                }
                if (["unconfigured", "paused", "limit_reached"].indexOf(followup.aiState) >= 0) {
                    return qsTr("AI 解释未运行；本地记录继续。")
                }
            }
        }
        if (phase === "report" && !isReportForSession && !!session.flightId) {
            return qsTr("这份报告不对应当前飞行，请在详情中核对日志。")
        }
        return ""
    }

    /** @brief Request the existing map preview; this card never applies or uploads a mission. */
    signal previewRequested()
    /** @brief Open full facts. @param section One of mission, flight or report. */
    signal detailsRequested(string section)
    /** @brief Forward the human click to the original confirmation flow. @param requestId Bound proposal ID. */
    signal takeoffRequested(string requestId)
    /** @brief Cancel a proposal only. @param requestId Bound proposal ID; this does not stop a flight. */
    signal cancelRequested(string requestId)
    /** @brief Request a retry of the existing ULog analysis pipeline. */
    signal retryReportRequested()

    visible: phase !== "idle"
    implicitHeight: content.implicitHeight + ScreenTools.defaultFontPixelHeight
    color: taskPalette.windowShade
    border.color: notice.length || analysis.state === "error" && phase === "report"
        ? taskPalette.warningText : taskPalette.buttonBorder
    radius: 3
    QGCPalette { id: taskPalette }

    ColumnLayout {
        id: content
        objectName: "aiCurrentTaskContent"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.margins: ScreenTools.defaultFontPixelHeight * 0.5
        spacing: ScreenTools.defaultFontPixelHeight * 0.3

        QGCLabel {
            Layout.fillWidth: true
            text: root.title
            font.bold: true
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
        QGCLabel {
            objectName: "aiCurrentTaskSummary"
            Layout.fillWidth: true
            text: root.summary
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 3
            elide: Text.ElideRight
        }
        QGCLabel {
            objectName: "missionReadinessStatus"
            Layout.fillWidth: true
            visible: root.notice.length > 0
            text: root.notice
            color: taskPalette.warningText
            textFormat: Text.PlainText
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 2
            elide: Text.ElideRight
        }
        Flow {
            Layout.fillWidth: true
            Layout.preferredHeight: childrenRect.height
            spacing: ScreenTools.defaultFontPixelWidth
            QGCButton {
                objectName: "aiPreviewMissionDraftButton"
                visible: root.phase === "draft" || root.phase === "upload"
                text: qsTr("查看地图 / 上传")
                onClicked: root.previewRequested()
            }
            QGCButton {
                objectName: "aiTaskTakeoffButton"
                visible: root.canTakeoff
                text: qsTr("起飞")
                onClicked: root.takeoffRequested(root.execution.requestId)
            }
            QGCButton {
                objectName: "aiTaskCancelButton"
                visible: root.canTakeoff
                text: qsTr("取消请求")
                onClicked: root.cancelRequested(root.execution.requestId)
            }
            QGCButton {
                objectName: "aiTaskRetryReportButton"
                visible: root.phase === "report" && root.analysis.state === "error"
                text: qsTr("重试")
                onClicked: root.retryReportRequested()
            }
            QGCButton {
                objectName: "aiTaskDetailsButton"
                text: root.phase === "report" ? root.analysis.state === "needs_selection"
                    ? qsTr("选择本次日志") : qsTr("查看报告") : qsTr("任务详情")
                onClicked: root.detailsRequested(root.detailSection)
            }
        }
    }
}
