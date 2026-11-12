/**
 * @file MissionUploadServiceTest.h
 * @brief Cover confirmed uploads, real MockLink readback and stale execution bindings.
 * @author Codex
 * @date 2026-11-12
 * @ingroup MissionManagerTest
 */
#pragma once

#include "UnitTest.h"

class MissionUploadServiceTest : public UnitTest
{
    Q_OBJECT

   private slots:
    void comparison_data();
    void comparison();
    void uploadRequiresSeparateHumanToken();
    void uploadAndReadback();
    void failedUploadAndRetry();
    void failedReadback();
    void mismatchedReadback();
    void bindingInvalidation_data();
    void bindingInvalidation();
    void preparationConflicts_data();
    void preparationConflicts();
    void offlineAndPendingRequirements();
    void homeDriftPreservesVerification();
};
