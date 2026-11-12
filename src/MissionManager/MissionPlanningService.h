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
#include <QtCore/QPointer>
#include <QtCore/QVariantMap>
#include <memory>

class MissionController;
class PlanMasterController;
class Vehicle;

class MissionPlanningService : public QObject
{
    Q_OBJECT
    Q_MOC_INCLUDE("MissionController.h")
    Q_MOC_INCLUDE("PlanMasterController.h")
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

    /** @brief Ask the native UI to show the current local preview; ignored when there is no draft. */
    Q_INVOKABLE void requestPreview();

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

    /**
     * @brief Prepare an explicit local application, binding both draft and current plan contents.
     * @param target Plan-view controller whose mission would be replaced; null is rejected.
     * @param draftId Draft identity the user has reviewed.
     * @param expectedRevision Draft revision the user has reviewed.
     * @return ok, applicationId and a replacement description; does not change the editor or aircraft.
     */
    Q_INVOKABLE QVariantMap prepareApplication(PlanMasterController *target, const QString &draftId,
                                               int expectedRevision);

    /**
     * @brief Apply only a previously prepared and still current local confirmation.
     * @param applicationId Token returned to the native UI by prepareApplication.
     * @return ok and the applied draft version, or a conflict; never uploads or starts a mission.
     */
    Q_INVOKABLE QVariantMap applyToPlan(const QString &applicationId);

    /**
     * @brief Dismiss a prepared local confirmation without discarding the draft.
     * @param applicationId Token to dismiss; unrelated tokens leave the active confirmation intact.
     */
    Q_INVOKABLE void dismissApplication(const QString &applicationId);

   signals:
    void draftChanged();
    void validationChanged();
    void previewRequested();

   private:
    QVariantMap storeDraft(const QVariantMap &request, bool is_replacement);
    QVariantMap failure(const QString &field, const QString &message, const QString &code);
    bool matchesVersion(const QString &draftId, int expectedRevision) const;
    QString applicationError(PlanMasterController *target) const;
    void clearApplication();

    QVariantMap draft_;
    QVariantMap validation_;
    std::unique_ptr<PlanMasterController> preview_;
    QJsonObject mission_document_;
    QPointer<PlanMasterController> application_target_;
    QPointer<Vehicle> application_vehicle_;
    QByteArray application_plan_signature_;
    QString application_id_;
    QString application_draft_id_;
    int application_revision_ = 0;
};
