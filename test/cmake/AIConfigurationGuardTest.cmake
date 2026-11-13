# @file AIConfigurationGuardTest.cmake
# @brief Verify clean AI defaults and rejection of packaged user settings.
# @author Codex
# @date 2026-11-13
cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/ValidateAIConfiguration.cmake")

# Each expected failure runs in its own process because the guard fails closed.
if(DEFINED VALIDATION_MODE)
    if(VALIDATION_MODE STREQUAL "metadata")
        qgc_validate_ai_defaults("${VALIDATION_INPUT}")
    elseif(VALIDATION_MODE STREQUAL "staging")
        qgc_validate_windows_package("${VALIDATION_INPUT}")
    else()
        message(FATAL_ERROR "Unknown validation mode.")
    endif()
    return()
endif()

if(NOT DEFINED TEST_DIRECTORY OR TEST_DIRECTORY STREQUAL "")
    message(FATAL_ERROR "Specify an isolated test directory.")
endif()
file(MAKE_DIRECTORY "${TEST_DIRECTORY}")

function(expect_validation name mode input should_pass expected_message)
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            "-DVALIDATION_MODE=${mode}" "-DVALIDATION_INPUT=${input}"
            -P "${CMAKE_CURRENT_LIST_FILE}"
        RESULT_VARIABLE VALIDATION_EXIT
        OUTPUT_VARIABLE VALIDATION_STDOUT
        ERROR_VARIABLE VALIDATION_STDERR
    )
    set(VALIDATION_OUTPUT "${VALIDATION_STDOUT}${VALIDATION_STDERR}")
    string(FIND "${VALIDATION_OUTPUT}" "dummy-private-credential" SECRET_OFFSET)
    if(NOT SECRET_OFFSET EQUAL -1)
        message(FATAL_ERROR "${name}: guard exposed a credential.")
    endif()
    if(should_pass)
        if(NOT VALIDATION_EXIT STREQUAL "0")
            message(FATAL_ERROR "${name}: clean input was rejected. ${VALIDATION_OUTPUT}")
        endif()
    else()
        if(VALIDATION_EXIT STREQUAL "0")
            message(FATAL_ERROR "${name}: unsafe input was accepted.")
        endif()
        string(FIND "${VALIDATION_OUTPUT}" "${expected_message}" MESSAGE_OFFSET)
        if(MESSAGE_OFFSET EQUAL -1)
            message(FATAL_ERROR "${name}: unexpected rejection. ${VALIDATION_OUTPUT}")
        endif()
    endif()
    message(STATUS "Passed: ${name}")
endfunction()

set(METADATA_FILE "${CMAKE_CURRENT_LIST_DIR}/../../src/Settings/AIAssistant.SettingsGroup.json")
expect_validation(clean_defaults metadata "${METADATA_FILE}" TRUE "")
file(READ "${METADATA_FILE}" CLEAN_METADATA)
string(JSON FACT_COUNT LENGTH "${CLEAN_METADATA}" "QGC.MetaData.Facts")
math(EXPR LAST_FACT "${FACT_COUNT} - 1")
foreach(INDEX RANGE ${LAST_FACT})
    string(JSON FACT_NAME GET "${CLEAN_METADATA}" "QGC.MetaData.Facts" ${INDEX} name)
    if(FACT_NAME STREQUAL "providerPreset")
        string(JSON UNSAFE_METADATA SET "${CLEAN_METADATA}" "QGC.MetaData.Facts" ${INDEX} default 0)
        set(EXPECTED_MESSAGE "AI provider default must be Custom")
    elseif(FACT_NAME MATCHES "^(endpointUrl|modelName|apiKey)$")
        string(JSON UNSAFE_METADATA SET "${CLEAN_METADATA}" "QGC.MetaData.Facts" ${INDEX}
            default [=["dummy-private-credential"]=])
        set(EXPECTED_MESSAGE "AI ${FACT_NAME} default must be an empty string")
    else()
        continue()
    endif()
    set(UNSAFE_FILE "${TEST_DIRECTORY}/${FACT_NAME}.json")
    file(WRITE "${UNSAFE_FILE}" "${UNSAFE_METADATA}")
    expect_validation("reject_${FACT_NAME}" metadata "${UNSAFE_FILE}" FALSE "${EXPECTED_MESSAGE}")
endforeach()

# A repeated field must not bypass validation after the first occurrence was checked.
string(JSON DUPLICATE_FACT GET "${CLEAN_METADATA}" "QGC.MetaData.Facts" ${LAST_FACT})
string(JSON DUPLICATE_FACT SET "${DUPLICATE_FACT}" name [=["apiKey"]=])
string(JSON DUPLICATE_FACT SET "${DUPLICATE_FACT}" default [=["dummy-private-credential"]=])
string(JSON DUPLICATE_METADATA SET "${CLEAN_METADATA}" "QGC.MetaData.Facts"
    ${FACT_COUNT} "${DUPLICATE_FACT}")
file(WRITE "${TEST_DIRECTORY}/duplicate.json" "${DUPLICATE_METADATA}")
expect_validation(reject_duplicate_key metadata "${TEST_DIRECTORY}/duplicate.json"
    FALSE "AI apiKey default must be an empty string")

set(CLEAN_STAGING "${TEST_DIRECTORY}/clean")
file(MAKE_DIRECTORY "${CLEAN_STAGING}/bin")
file(WRITE "${CLEAN_STAGING}/bin/qt.conf" [=[[Paths]
Prefix=.
]=])
expect_validation(allow_qt_config staging "${CLEAN_STAGING}" TRUE "")

set(PROFILE_STAGING "${TEST_DIRECTORY}/profile")
file(MAKE_DIRECTORY "${PROFILE_STAGING}/bin")
file(WRITE "${PROFILE_STAGING}/bin/QGroundControl Daily.ini" [=[[General]
]=])
expect_validation(reject_qgc_profile staging "${PROFILE_STAGING}" FALSE "Remove QGC user settings")

set(RENAMED_STAGING "${TEST_DIRECTORY}/renamed")
file(MAKE_DIRECTORY "${RENAMED_STAGING}/bin")
file(WRITE "${RENAMED_STAGING}/bin/preferences.ini" [=[[AIConsole]
apiKey=dummy-private-credential
]=])
expect_validation(reject_renamed_profile staging "${RENAMED_STAGING}" FALSE "Remove AI user settings")
expect_validation(reject_missing_staging staging "${TEST_DIRECTORY}/missing" FALSE "does not exist")
