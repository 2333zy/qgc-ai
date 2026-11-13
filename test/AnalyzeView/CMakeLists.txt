target_sources(${CMAKE_PROJECT_NAME}
    PRIVATE
        ExifParserTest.cc
        ExifParserTest.h
        # GeoTagControllerTest.cc
        # GeoTagControllerTest.h
        LogDownloadTest.cc
        LogDownloadTest.h
        MavlinkLogTest.cc
        MavlinkLogTest.h
        AIDiagnosticControllerTest.cc
        AIDiagnosticControllerTest.h
        MissionDraftToolsTest.cc
        MissionDraftToolsTest.h
        AIAssistantDockTest.cc
        AIAssistantDockTest.h
        PreflightCheckTest.cc
        PreflightCheckTest.h
        PreflightTestHelpers.h
        FlightTaskServiceTest.cc
        FlightTaskServiceTest.h
        MissionPlanSummaryTest.cc
        MissionPlanSummaryTest.h
        FlightSessionServiceTest.cc
        FlightSessionServiceTest.h
        FlightFollowupServiceTest.cc
        FlightFollowupServiceTest.h
        FlightReportBuilderTest.cc
        FlightReportBuilderTest.h
        FlightLogAnalysisServiceTest.cc
        FlightLogAnalysisServiceTest.h
        PX4LogParserTest.cc
        PX4LogParserTest.h
        # ULogParserTest.cc
        # ULogParserTest.h
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# https://github.com/ianare/exif-samples
# qt_add_resources(${CMAKE_PROJECT_NAME} "AnalyzeViewTest_res"
#     PREFIX "/"
#     FILES
#         DSCN0010.jpg
#         # SampleULog.ulg
# )
