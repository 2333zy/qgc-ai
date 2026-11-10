/****************************************************************************
 *
 *   (c) 2009-2016 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

#include "LogDownloadTest.h"
#include "LogDownloadController.h"
#include "LogEntry.h"
#include "MockLink.h"
#include "MultiSignalSpyV2.h"
#include "QmlObjectListModel.h"

#include "MultiVehicleManager.h"
#include "MAVLinkProtocol.h"
#include "Vehicle.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QTemporaryDir>
#include <QtTest/QTest>
#include <QtTest/QSignalSpy>

void LogDownloadTest::_downloadTest()
{
    MultiVehicleManager::instance()->init();
    MAVLinkProtocol::instance()->init();

    _connectMockLink(MAV_AUTOPILOT_PX4);

    LogDownloadController *const controller = new LogDownloadController(this);
    MultiSignalSpyV2 *multiSpyLogDownloadController = new MultiSignalSpyV2(this);
    QVERIFY(multiSpyLogDownloadController->init(controller));

    controller->refresh();
    QVERIFY(multiSpyLogDownloadController->waitForSignal("requestingListChanged", 10000));
    multiSpyLogDownloadController->clearAllSignals();
    if (controller->_getRequestingList()) {
        QVERIFY(multiSpyLogDownloadController->waitForSignal("requestingListChanged", 10000));
        QCOMPARE(controller->_getRequestingList(), false);
    }
    multiSpyLogDownloadController->clearAllSignals();

    QmlObjectListModel *const model = controller->_getModel();
    QVERIFY(model);
    model->value<QGCLogEntry*>(0)->setSelected(true);

    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString downloadTo = temporary.path();
    QSignalSpy completions(controller, &LogDownloadController::logDownloadCompleted);
    QSignalSpy failures(controller, &LogDownloadController::logDownloadFailed);
    QVERIFY(!controller->downloadLog(nullptr, 0, downloadTo));
    controller->download(downloadTo);
    QVERIFY(multiSpyLogDownloadController->waitForSignal("downloadingLogsChanged", 10000));
    multiSpyLogDownloadController->clearAllSignals();
    if (controller->_getDownloadingLogs()) {
        QVERIFY(multiSpyLogDownloadController->waitForSignal("downloadingLogsChanged", 10000));
        QCOMPARE(controller->_getDownloadingLogs(), false);
    }
    multiSpyLogDownloadController->clearAllSignals();

    const QString downloadFile = QDir(downloadTo).filePath("log_0_UnknownDate.ulg");
    QVERIFY(UnitTest::fileCompare(downloadFile, _mockLink->logDownloadFile()));
    QTRY_COMPARE(completions.count(), 1);
    QCOMPARE(completions.first().at(0).value<Vehicle*>(), controller->vehicle());
    QCOMPARE(completions.first().at(1).toUInt(), 0u);
    QCOMPARE(completions.first().at(2).toString(), QFileInfo(downloadFile).absoluteFilePath());
    QVERIFY(!controller->busy());
    QVERIFY(failures.isEmpty());

    // Downloading the same ID must keep the duplicate inside the requested folder.
    QVERIFY(controller->downloadLog(controller->vehicle(), 0, downloadTo));
    QTRY_COMPARE_WITH_TIMEOUT(completions.count(), 2, 10000);
    const QString duplicate = completions.last().at(2).toString();
    QCOMPARE(QFileInfo(duplicate).absolutePath(), temporary.path());
    QVERIFY(duplicate != downloadFile);
    QVERIFY(UnitTest::fileCompare(duplicate, _mockLink->logDownloadFile()));

    QVERIFY(controller->downloadLog(controller->vehicle(), 0, downloadTo));
    controller->cancel();
    QTRY_COMPARE(failures.count(), 1);
    QCOMPARE(completions.count(), 2);
    QVERIFY(!controller->busy());

    delete controller;
}
