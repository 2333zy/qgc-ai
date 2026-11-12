/**
 * @file MissionUploadService.h
 * @brief Verify a human-approved draft upload against a fresh aircraft mission download.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#pragma once

#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QVariantMap>

class PlanMasterController;
class Vehicle;

class MissionUploadService : public QObject
{
    Q_OBJECT

   public:
    /** @brief Create a passive verifier. @param parent Optional Qt lifetime owner. */
    explicit MissionUploadService(QObject *parent = nullptr);
    /** @return Upload, readback and verification facts, distinct from flight authorization. */
    QVariantMap state() const;
    /** @return Whether the native upload or its mandatory readback is pending. */
    bool busy() const;
    /** @brief Revoke this version's execution binding. @param reason Explanation shown to the user. */
    void invalidate(const QString &reason);
    /**
     * @brief Check the current binding again before exposing or consuming a takeoff confirmation.
     * @param vehicle Aircraft to execute on; null cannot match a verified binding.
     * @return Blocking reasons for a managed aircraft; ordinary non-draft missions remain independent.
     */
    QStringList executionProblems(Vehicle *vehicle) const;
    /** @param vehicle Aircraft being reviewed. @return Verified provenance, or an empty map. */
    QVariantMap verifiedBinding(Vehicle *vehicle) const;

   signals:
    void changed();
    void verified();

   private:
    friend class MissionPlanningService;
    friend class MissionUploadServiceTest;
    // Only the local human-confirmation path can begin an upload; there is no model tool for this method.
    bool start(PlanMasterController *target, const QVariantMap &draft);
    static QString uploadError(PlanMasterController *target);
    static QJsonObject editorMission(PlanMasterController *target);
    static QStringList compare(const QJsonObject &expected, const QJsonObject &actual);
    QStringList bindingProblems() const;
    void setState(const QString &state, const QString &message);
    void uploadFinished(bool has_error);
    void readbackFinished(bool is_removal);
    void readback();
    void checkBinding();
    void detach();

    QVariantMap state_;
    QPointer<PlanMasterController> target_;
    QPointer<Vehicle> vehicle_;
    QList<QMetaObject::Connection> connections_;
    QJsonObject expected_;
    QJsonObject editor_snapshot_;
    QTimer watchdog_;
    QTimer binding_timer_;
    bool is_own_transaction_ = false;
    static constexpr int TRANSACTION_TIMEOUT_MS = 60000;
    static constexpr int BINDING_POLL_MS = 200;
};
