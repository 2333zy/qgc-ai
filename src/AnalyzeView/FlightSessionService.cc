#include "FlightSessionService.h"

#include "Vehicle.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QUuid>

FlightSessionService::FlightSessionService(QObject *parent)
    : QObject(parent)
{
}

QString FlightSessionService::routeContentHash(const QJsonObject &mission)
{
    QJsonArray items;
    for (const QJsonValue &value : mission.value(QStringLiteral("items")).toArray()) {
        const QJsonObject item = value.toObject();
        QJsonObject content;
        for (const QString &key : {QStringLiteral("sequenceNumber"), QStringLiteral("command"), QStringLiteral("frame"),
                                  QStringLiteral("autoContinue"), QStringLiteral("parameters")}) {
            content.insert(key, item.value(key));
        }
        items.append(content);
    }
    // Exclude progress, sync flags and other observations from route identity.
    const QJsonObject content{{QStringLiteral("version"), 1}, {QStringLiteral("items"), items}};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(content).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256).toHex());
}

QString FlightSessionService::beginSession(Vehicle *vehicle, const QVariantMap &request, const QVariantMap &readiness,
                                           const QVariantMap &preflightReport, const QJsonObject &snapshot)
{
    const QString requestId = request.value(QStringLiteral("requestId")).toString();
    if (!vehicle || requestId.isEmpty()) return {};
    if (_session.value(QStringLiteral("requestId")).toString() == requestId) {
        return _session.value(QStringLiteral("flightId")).toString();
    }
    const QString flightId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    _session = {
        {QStringLiteral("schemaVersion"), 1},
        {QStringLiteral("flightId"), flightId},
        {QStringLiteral("requestId"), requestId},
        {QStringLiteral("checkId"), readiness.value(QStringLiteral("checkId"))},
        {QStringLiteral("vehicleSessionId"), readiness.value(QStringLiteral("vehicleSessionId"))},
        {QStringLiteral("vehicleId"), vehicle->id()},
        {QStringLiteral("vehicleIdentity"), QVariantMap{
            {QStringLiteral("systemId"), vehicle->id()},
            {QStringLiteral("componentId"), vehicle->defaultComponentId()},
            {QStringLiteral("uid"), vehicle->vehicleUID() ? QString::number(vehicle->vehicleUID()) : QString()},
            {QStringLiteral("firmwareMajor"), vehicle->firmwareMajorVersion()},
            {QStringLiteral("firmwareMinor"), vehicle->firmwareMinorVersion()},
            {QStringLiteral("firmwarePatch"), vehicle->firmwarePatchVersion()}}},
        {QStringLiteral("routeContentHash"), routeContentHash(snapshot.value(QStringLiteral("mission")).toObject())},
        {QStringLiteral("mission"), snapshot.value(QStringLiteral("mission")).toObject().toVariantMap()},
        {QStringLiteral("home"), snapshot.value(QStringLiteral("home")).toObject().toVariantMap()},
        {QStringLiteral("preflightReport"), preflightReport},
        {QStringLiteral("profile"), request.value(QStringLiteral("profile"))},
        {QStringLiteral("createdAtUtc"), now},
        {QStringLiteral("confirmedAtUtc"), request.value(QStringLiteral("confirmedAtUtc"), now)},
        {QStringLiteral("state"), QStringLiteral("awaiting_takeoff")},
        {QStringLiteral("startupState"), QStringLiteral("setting_mode")},
        {QStringLiteral("statusText"), tr("Flight session created; waiting for takeoff confirmation.")},
        {QStringLiteral("missionCompletion"), QStringLiteral("unknown")},
        {QStringLiteral("storage"), QStringLiteral("memory_only")}
    };
    _history.append(_session);
    if (_history.size() > 50) _history.removeFirst();
    _publish();
    return flightId;
}

void FlightSessionService::updateStartup(const QString &requestId, const QString &state, const QString &text)
{
    if (requestId.isEmpty() || _session.value(QStringLiteral("requestId")).toString() != requestId) return;
    if (_session.value(QStringLiteral("startupState")).toString() == state
        && _session.value(QStringLiteral("startupStatusText")).toString() == text) return;
    _session.insert(QStringLiteral("startupState"), state);
    _session.insert(QStringLiteral("startupStatusText"), text);
    _publish();
}

void FlightSessionService::_publish()
{
    if (!_history.isEmpty()) _history.last() = _session;
    emit sessionChanged();
}
