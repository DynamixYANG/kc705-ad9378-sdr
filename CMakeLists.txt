cmake_minimum_required(VERSION 3.16)
project(kc705-ad9378-sdr VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
add_compile_options(-Wall -Wextra)

option(KC705_BUILD_SOAPY "Build the SoapySDR module" ON)
option(KC705_BUILD_TESTS "Build unit tests" ON)
option(KC705_BUILD_GUI "Build the Qt configuration GUI (kc705-gui)" ON)

# Generated headers must match the YAML sources.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_custom_target(regmap_check ALL
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/regmap/gen_regmap.py --check ${CMAKE_SOURCE_DIR}
        COMMENT "Checking generated register map headers")
endif()

# Firmware RPC core + simulated radio, compiled for the host (used by the device model)
add_library(kc705_cfgd_sim STATIC
    firmware/kc705-cfgd/src/rpc_server.c
    firmware/kc705-cfgd/src/use_case.c
    firmware/kc705-cfgd/src/radio_sim.c)
target_include_directories(kc705_cfgd_sim PUBLIC common/include firmware/kc705-cfgd/src)

find_package(Threads REQUIRED)

add_library(kc705 STATIC
    host/libkc705/src/Transport.cpp
    host/libkc705/src/Convert.cpp
    host/libkc705/src/Stream.cpp
    host/libkc705/src/RpcClient.cpp
    host/libkc705/src/Device.cpp
    host/libkc705/src/Burst.cpp
    host/libkc705/src/UdpTransport.cpp
    host/libkc705/src/PcieTransport.cpp
    host/libkc705/src/Link.cpp
    host/sim/DeviceModel.cpp
    host/sim/MockTransport.cpp)
target_include_directories(kc705 PUBLIC host/libkc705/include common/include PRIVATE host/sim)
target_link_libraries(kc705 PUBLIC kc705_cfgd_sim Threads::Threads)

add_executable(kc705-sim host/sim/kc705_sim_main.cpp)
target_include_directories(kc705-sim PRIVATE host/sim)
target_link_libraries(kc705-sim kc705)
install(TARGETS kc705-sim RUNTIME DESTINATION bin)

if(KC705_BUILD_GUI)
    find_package(QT NAMES Qt6 Qt5 COMPONENTS Widgets QUIET)
    if(QT_FOUND)
        find_package(Qt${QT_VERSION_MAJOR} COMPONENTS Widgets QUIET)
    endif()
    if(QT_FOUND AND Qt${QT_VERSION_MAJOR}Widgets_FOUND)
        set(CMAKE_AUTOMOC ON)
        add_executable(kc705-gui host/gui/main.cpp host/gui/MainWindow.cpp host/gui/DeviceWorker.cpp
                                 host/gui/SpectrumView.cpp)
        target_link_libraries(kc705-gui kc705 Qt${QT_VERSION_MAJOR}::Widgets)
        install(TARGETS kc705-gui RUNTIME DESTINATION bin)
        if(KC705_BUILD_TESTS)
            enable_testing()
            add_test(NAME kc705_gui_selftest
                     COMMAND kc705-gui transport=mock --shots ${CMAKE_BINARY_DIR}/gui_shots)
            set_tests_properties(kc705_gui_selftest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
        endif()
        set(CMAKE_AUTOMOC OFF)
    else()
        message(WARNING "Qt Widgets not found: skipping kc705-gui (apt install qt6-base-dev libgl1-mesa-dev)")
    endif()
endif()

if(KC705_BUILD_SOAPY)
    find_package(SoapySDR CONFIG)
    if(SoapySDR_FOUND)
        SOAPY_SDR_MODULE_UTIL(
            TARGET kc705Support
            SOURCES host/soapy/Registration.cpp host/soapy/KC705Device.cpp host/soapy/KC705Streaming.cpp
            LIBRARIES kc705)
    else()
        message(WARNING "SoapySDR not found: skipping the SoapySDR module (apt install libsoapysdr-dev)")
    endif()
endif()

if(KC705_BUILD_TESTS)
    find_package(GTest)
    if(GTest_FOUND)
        enable_testing()
        add_executable(kc705_tests
            host/tests/test_packet.cpp
            host/tests/test_convert.cpp
            host/tests/test_rpc.cpp
            host/tests/test_stream.cpp
            host/tests/test_burst.cpp
            host/tests/test_udp.cpp
            host/tests/test_pcie.cpp
            host/tests/test_link.cpp)
        target_include_directories(kc705_tests PRIVATE host/sim host/libkc705/src)
        target_link_libraries(kc705_tests kc705 GTest::gtest_main)
        target_compile_definitions(kc705_tests PRIVATE KC705_SIM_PATH="$<TARGET_FILE:kc705-sim>")
        add_dependencies(kc705_tests kc705-sim)
        include(GoogleTest)
        gtest_discover_tests(kc705_tests)
        if(SoapySDR_FOUND)
            add_executable(kc705_soapy_tests host/tests/test_soapy.cpp)
            target_link_libraries(kc705_soapy_tests SoapySDR GTest::gtest_main)
            target_compile_definitions(kc705_soapy_tests PRIVATE KC705_MODULE_PATH="$<TARGET_FILE:kc705Support>")
            add_dependencies(kc705_soapy_tests kc705Support)
            gtest_discover_tests(kc705_soapy_tests)
        endif()
    else()
        message(WARNING "GoogleTest not found: tests disabled (apt install libgtest-dev)")
    endif()
endif()
