/**
 * @file MissionDraftMapVisual.qml
 * @brief Show the isolated native draft geometry alongside the current plan.
 * @author Codex
 * @date 2026-11-12
 * @ingroup QmlControls
 */
import QtQuick
import QtLocation

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Palette
import QGroundControl.ScreenTools

Item {
    id: root
    property var map
    property var missionController
    property var waypointNames: []
    property bool isActive: true
    readonly property var draftPoints: {
        const result = []
        if (!missionController || !missionController.visualItems) {
            return result
        }
        const items = missionController.visualItems
        // Home is shown as the origin; the coincident takeoff item is represented by its route leg.
        for (let i = 0; i < items.count; ++i) {
            const item = items.get(i)
            if (item && item.specifiesCoordinate && item.coordinate.isValid && !item.isTakeoffItem) {
                // Landing shares the final waypoint position and must not obscure its label.
                if (i === items.count - 1) {
                    continue
                }
                const pointIndex = i - 2
                const name = pointIndex >= 0 && pointIndex < waypointNames.length
                        ? waypointNames[pointIndex] : String(pointIndex + 1)
                result.push({ coordinate: item.coordinate,
                              label: i === 0 ? qsTr("草稿起点") : qsTr("草稿 %1").arg(name) })
            }
        }
        return result
    }

    MapItemView {
        parent: root.map
        model: root.isActive && root.missionController ? root.missionController.simpleFlightPathSegments : null
        add: null
        remove: null
        delegate: MapPolyline {
            objectName: "missionDraftSegment"
            required property var object
            line.width: 4
            line.color: "#16c5d4"
            opacity: 0.85
            z: QGroundControl.zOrderWaypointLines + 2
            path: object ? [object.coordinate1, object.coordinate2] : []
        }
    }
    MapItemView {
        parent: root.map
        model: root.isActive ? root.draftPoints : []
        add: null
        remove: null
        delegate: MapQuickItem {
            objectName: "missionDraftMarker"
            required property var modelData
            coordinate: modelData.coordinate
            anchorPoint.x: marker.width / 2
            anchorPoint.y: marker.height / 2
            z: QGroundControl.zOrderMapItems + 2
            sourceItem: Rectangle {
                id: marker
                width: label.implicitWidth + ScreenTools.defaultFontPixelWidth * 2
                height: label.implicitHeight + ScreenTools.defaultFontPixelHeight * 0.6
                radius: height / 2
                color: "#124950"
                border.color: "#16c5d4"
                border.width: 2
                QGCLabel {
                    id: label
                    anchors.centerIn: parent
                    text: modelData.label
                    color: "white"
                    textFormat: Text.PlainText
                }
            }
        }
    }
}
