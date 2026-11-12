/**
 * @file MissionPlanningService.h
 * @brief Own an isolated, versioned ordinary PX4 multicopter mission draft.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#pragma once

#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QVariantMap>
#include <memory>

class MissionController;
class PlanMasterController;

class MissionPlanningService : public QObject
{
    Q_OBJECT
    Q_MOC_INCLUDE("MissionController.h")
    Q_PROPERTY(QVariantMap draft READ draft NOTIFY draftChanged)
    Q_PROPERTY(QVariantMap validation READ validation NOTIFY validationChanged)
    Q_PROPERTY(bool hasDraft READ hasDraft NOTIFY draftChanged)
    Q_PROPERTY(MissionController *previewController READ previewController NOTIFY draftChanged)

   public:
    /** @brief Create an empty local service. @param parent Qt lifetime owner, optionally null. */
    explicit MissionPlanningService(QObject *parent = nullptr);
    /** @brief Release the isolated native draft controller. */
    ~MissionPlanningService() override;

    /** @return The last valid draft, including identity, SI units and pending requirements. */
    QVariantMap draft() const;
    /** @return The result of the most recent validation or version check. */
    QVariantMap validation() const;
    /** @return Whether a valid draft is available. */
    bool hasDraft() const;
    /** @return Native read-only preview source, or null when there is no draft. */
    MissionController *previewController() const;
    /** @return Mission JSON produced by native QGC serialization; empty when no draft exists. */
    QJsonObject missionDocument() const;

    /**
     * @brief Validate a complete request before publishing a new isolated draft.
     * @param request WGS84 coordinates, relative-Home heights in metres and speed in m/s.
     * @return ok, draft and errors; failures preserve the previously valid draft.
     */
    Q_INVOKABLE QVariantMap createDraft(const QVariantMap &request);

    /**
     * @brief Atomically replace the contents of an existing draft.
     * @param draftId Identity obtained from the last successful request.
     * @param expectedRevision Revision the caller has reviewed.
     * @param request Complete replacement request, using the same units as createDraft.
     * @return ok, draft and errors; stale versions leave the draft unchanged.
     */
    Q_INVOKABLE QVariantMap replaceDraft(const QString &draftId, int expectedRevision, const QVariantMap &request);

    /**
     * @brief Discard only the reviewed version of the local draft.
     * @param draftId Identity to discard.
     * @param expectedRevision Revision to discard.
     * @return ok and errors; never changes the plan editor or aircraft mission.
     */
    Q_INVOKABLE QVariantMap cancelDraft(const QString &draftId, int expectedRevision);

   signals:
    void draftChanged();
    void validationChanged();

   private:
    QVariantMap storeDraft(const QVariantMap &request, bool is_replacement);
    QVariantMap failure(const QString &field, const QString &message, const QString &code);
    bool matchesVersion(const QString &draftId, int expectedRevision) const;

    QVariantMap draft_;
    QVariantMap validation_;
    std::unique_ptr<PlanMasterController> preview_;
    QJsonObject mission_document_;
};
