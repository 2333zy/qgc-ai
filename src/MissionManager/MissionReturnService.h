/**
 * @file MissionReturnService.h
 * @brief Bind a human-confirmed PX4 return-height write and independent readback to a draft and aircraft.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManager
 */
#pragma once

#include <QtCore/QElapsedTimer>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>
#include <QtCore/QVariantMap>

class Vehicle;

class MissionReturnService : public QObject
{
    Q_OBJECT

   public:
    /** @param parent Optional Qt lifetime owner. @brief Observe the active aircraft without sending writes. */
    explicit MissionReturnService(QObject *parent = nullptr);
    /** @return The current aircraft's cached configuration, with metadata and unknowns. */
    QVariantMap configuration() const;
    /** @return Preparation, write acknowledgement and readback facts for the last human operation. */
    QVariantMap state() const;
    /** @return Whether a read/write transaction is still pending. */
    bool busy() const;
    /** @param draft Draft identity/version to match. @return Current verified binding, or an empty map. */
    QVariantMap verifiedBinding(const QVariantMap &draft) const;
    /**
     * @param vehicle Aircraft to execute on; null cannot satisfy a nonempty binding.
     * @param binding Saved verification record from an upload or flight proposal.
     * @return Why the saved setting is no longer valid; an empty binding has no requirement.
     */
    QStringList bindingProblems(Vehicle *vehicle, const QVariantMap &binding) const;
    /** @param vehicle Aircraft or null. @return Why an in-progress parameter transaction blocks takeoff. */
    QStringList executionProblems(Vehicle *vehicle) const;

   signals:
    void changed();

   private:
    friend class MissionPlanningService;
    friend class MissionReturnServiceTest;
    QVariantMap prepare(const QVariantMap &draft);
    QVariantMap confirm(const QString &confirmationId, const QVariantMap &draft);
    void dismiss(const QString &confirmationId);
    void invalidate(const QString &reason);
    void bindVehicle(Vehicle *vehicle);
    void observeParameters();
    void received(const QString &name, const QVariant &value);
    void beginRead(const QString &phase);
    void finishRead();
    void verify();
    void guard();
    void setState(const QString &phase, const QString &message);
    QString operationError() const;
    static QVariantMap failure(const QString &message);

    QPointer<Vehicle> vehicle_;
    QList<QMetaObject::Connection> vehicle_connections_;
    QList<QMetaObject::Connection> parameter_connections_;
    QString session_id_;
    QString confirmation_id_;
    QElapsedTimer confirmation_age_;
    QVariantMap state_;
    QVariantMap baseline_parameters_;
    QByteArray expected_signature_;
    QSet<QString> pending_reads_;
    QTimer watchdog_;
    QTimer guard_timer_;
    static constexpr int CONFIRMATION_TIMEOUT_MS = 120000;
    // Native parameter retries normally finish in 18 seconds; retain time for their final response.
    static constexpr int TRANSACTION_TIMEOUT_MS = 25000;
    static constexpr int GUARD_INTERVAL_MS = 200;
};
