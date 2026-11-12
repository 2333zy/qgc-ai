/**
 * @file MissionReturnSettingsTest.cc
 * @brief Verify actual MockLink values, metadata bounds, unknowns and read-only behavior.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#include "MissionReturnSettingsTest.h"

#include <QtTest/QSignalSpy>
#include <QtTest/QTest>
#include <limits>

#include "Fact.h"
#include "MissionReturnSettings.h"
#include "ParameterManager.h"
#include "Vehicle.h"

void MissionReturnSettingsTest::unavailable()
{
    const QVariantMap facts = MissionReturnSettings::snapshot(nullptr);
    QVERIFY(!facts.value("available").toBool());
    QCOMPARE(facts.value("unknownParameters").toStringList().size(), 6);
    QVERIFY(!MissionReturnSettings::altitudeError(nullptr, 10.0).isEmpty());
    QVERIFY(!MissionReturnSettings::equivalent(std::numeric_limits<double>::quiet_NaN(), 10.0));
}

void MissionReturnSettingsTest::aircraftFactsAndBounds()
{
    _connectMockLink();
    Fact *altitude = _vehicle->parameterManager()->getParameter(-1, "RTL_RETURN_ALT");
    QSignalSpy writes(altitude, &Fact::containerRawValueChanged);
    const QVariantMap facts = MissionReturnSettings::snapshot(_vehicle);
    QVERIFY(facts.value("available").toBool());
    const QVariantMap parameters = facts.value("parameters").toMap();
    const QVariantMap height = parameters.value("RTL_RETURN_ALT").toMap();
    QCOMPARE(height.value("unit").toString(), QString("m"));
    QVERIFY(MissionReturnSettings::equivalent(height.value("value").toDouble(), altitude->rawValue().toDouble()));
    QVERIFY(facts.value("unknownParameters").toStringList().contains("RTL_TYPE"));
    QVERIFY(!facts.value("exactReturnAltitudeGuaranteed").toBool());
    QVERIFY(!facts.value("parameterWritePerformed").toBool());
    QVERIFY(facts.value("caveats").toStringList().join(' ').contains("已更高"));
    QVERIFY(!MissionReturnSettings::signature(_vehicle).isEmpty());
    QVERIFY2(MissionReturnSettings::altitudeError(_vehicle, 10.0).isEmpty(),
             qPrintable(MissionReturnSettings::altitudeError(_vehicle, 10.0)));
    QVERIFY(!MissionReturnSettings::altitudeError(_vehicle, 0.0).isEmpty());
    QVERIFY(!MissionReturnSettings::altitudeError(_vehicle, 501.0).isEmpty());
    QVERIFY(!MissionReturnSettings::altitudeError(_vehicle, std::numeric_limits<double>::infinity()).isEmpty());
    altitude->metaData()->setRawMax(20.0);
    QVERIFY(!MissionReturnSettings::altitudeError(_vehicle, 21.0).isEmpty());
    QVERIFY(MissionReturnSettings::altitudeError(_vehicle, 20.0).isEmpty());
    QCOMPARE(writes.count(), 0);
    QCOMPARE(_mockLink->receivedMavCommandCount(MAV_CMD_COMPONENT_ARM_DISARM), 0);
}
