# SleepVue host unit tests — the watch service's epoch, staging and storage
# code compiled for the desktop and run against the SDK's kernel test
# doubles (in-memory filesystem, stub comm/system). See README.md here.
cmake_minimum_required(VERSION 3.21)
project(sleepvue-host-tests CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")
if(DEFINED ENV{UNA_SDK})
    set(UNA_SDK_ROOT "$ENV{UNA_SDK}")
else()
    set(UNA_SDK_ROOT "${REPO_ROOT}/una-sdk")
endif()
if(NOT EXISTS "${UNA_SDK_ROOT}/Tests/Host/support/KernelTestDoubles.hpp")
    message(FATAL_ERROR "SDK host test support not found under ${UNA_SDK_ROOT} "
                        "(needs una-sdk >= 1.5; set UNA_SDK or clone it to una-sdk/)")
endif()

set(SDK_HOST "${UNA_SDK_ROOT}/Tests/Host")
set(APP_LIBS "${CMAKE_CURRENT_LIST_DIR}/../../Software/Libs")

# Real nights (gitignored, local only); tests that need them skip without.
set(SLEEPVUE_NIGHTS_DIR "${REPO_ROOT}/nights" CACHE PATH "Recorded nights for replay tests")

include(${SDK_HOST}/cmake/FetchGoogleTest.cmake)

add_executable(sleepvue-host-tests
    support/HostClock.cpp
    HrFilter_test.cpp
    Epoch_test.cpp
    Session_test.cpp
    Recovery_test.cpp
    RealNights_test.cpp
    SleepPeriod_test.cpp

    # Code under test, exactly as the watch builds it
    "${APP_LIBS}/Sources/Service.cpp"
    "${APP_LIBS}/Sources/SleepFitWriter.cpp"
    "${APP_LIBS}/Sources/SleepPeriod.cpp"

    # SDK pieces the service links against
    "${SDK_HOST}/support/KernelTestDoubles.cpp"
    "${UNA_SDK_ROOT}/Libs/Source/UnaLogger/Logger.cpp"
    "${UNA_SDK_ROOT}/Libs/Source/SensorLayer/SensorConnection.cpp"
    "${UNA_SDK_ROOT}/Libs/Source/Fit/FitCrc.cpp"
    "${UNA_SDK_ROOT}/Libs/Source/Fit/FitWriter.cpp"
    "${UNA_SDK_ROOT}/Libs/Source/JSON/JsonStreamReader.cpp"
    "${UNA_SDK_ROOT}/ThirdParty/coreJSON/source/core_json.c"
)

target_include_directories(sleepvue-host-tests PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/support"
    "${APP_LIBS}/Header"
    "${SDK_HOST}/support"
    "${SDK_HOST}"
    "${UNA_SDK_ROOT}/Libs/Header"
    "${UNA_SDK_ROOT}/ThirdParty/coreJSON/source/include"
)

target_compile_definitions(sleepvue-host-tests PRIVATE
    SLEEPVUE_NIGHTS_DIR="${SLEEPVUE_NIGHTS_DIR}"
)

if(NOT MSVC)
    target_compile_options(sleepvue-host-tests PRIVATE -Wall -Wextra)
endif()

target_link_libraries(sleepvue-host-tests PRIVATE GTest::gtest GTest::gmock)

enable_testing()
add_test(NAME sleepvue-host-tests COMMAND sleepvue-host-tests)
