#
# Aspia Project
# Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program. If not, see <https://www.gnu.org/licenses/>.
#

include(translations)

list(APPEND SOURCE_CONSOLE
    monitoring_archive.cc
    monitoring_archive.h
    monitoring_controller.cc
    monitoring_controller.h
    monitoring_request.cc
    monitoring_request.h
    monitoring_model.cc
    monitoring_model.h
    monitoring_report.cc
    monitoring_report.h
    monitoring_widget.cc
    monitoring_widget.h
    remote_journal.h
    program_panel.h
    usage_panel.h
    live_network.h
    program_catalog.h
    program_pool.h
    timeline_view.h
    traffic_log.h
    traffic_meter_display.h
    address_book_dialog.cc
    address_book_dialog.h
    address_book_dialog.ui
    address_book_tab.cc
    address_book_tab.h
    address_book_tab.ui
    application.cc
    application.h
    computer_dialog.cc
    computer_dialog.h
    computer_dialog.ui
    computer_dialog_desktop.cc
    computer_dialog_desktop.h
    computer_dialog_desktop.ui
    computer_dialog_general.cc
    computer_dialog_general.h
    computer_dialog_general.ui
    computer_dialog_parent.cc
    computer_dialog_parent.h
    computer_dialog_parent.ui
    computer_dialog_tab.h
    computer_drag.h
    computer_factory.cc
    computer_factory.h
    computer_group_dialog.cc
    computer_group_dialog.h
    computer_group_dialog.ui
    computer_group_dialog_desktop.cc
    computer_group_dialog_desktop.h
    computer_group_dialog_desktop.ui
    computer_group_dialog_general.cc
    computer_group_dialog_general.h
    computer_group_dialog_general.ui
    computer_group_dialog_parent.cc
    computer_group_dialog_parent.h
    computer_group_dialog_parent.ui
    computer_group_dialog_tab.h
    computer_group_drag.h
    computer_group_item.cc
    computer_group_item.h
    computer_group_mime_data.h
    computer_group_tree.cc
    computer_group_tree.h
    computer_item.cc
    computer_item.h
    computer_visual.h
    network_intervals.h
    network_plot.h
    computer_mime_data.h
    computer_tree.cc
    computer_tree.h
    console.rc
    main.cc
    fast_connect_dialog.cc
    fast_connect_dialog.h
    fast_connect_dialog.ui
    import_export_util.cc
    import_export_util.h
    cleanup_request.cc
    cleanup_request.h
    network_diagnostics_request.cc
    network_diagnostics_request.h
    network_diagnostics_model.cc
    network_diagnostics_model.h
    network_diagnostics_widget.cc
    network_diagnostics_widget.h
    host_update_request.cc
    host_update_request.h
    shadow_copies_request.cc
    shadow_copies_request.h
    shadow_copies_pane.cc
    shadow_copies_pane.h
    network_resources_widget.cc
    network_resources_widget.h
    network_resources_model.cc
    network_resources_model.h
    network_resources_request.cc
    network_resources_request.h
    display_units.h
    capacity_delegate.h
    diagnostic_request.cc
    diagnostic_request.h
    diagnostic_report.cc
    diagnostic_report.h
    diagnostic_widget.cc
    host_preferences_dialog.h
    host_preferences_dialog.cc
    disk_review_dialog.h
    diagnostic_widget.h
    inventory_dialog.cc
    inventory_dialog.h
    inventory_report.cc
    inventory_report.h
    main_window.cc
    main_window.h
    main_window.ui
    mru.cc
    mru.h
    mru_action.cc
    mru_action.h
    open_address_book_dialog.cc
    open_address_book_dialog.h
    open_address_book_dialog.ui
    settings.cc
    settings.h
    statusbar.cc
    statusbar.h
    update_settings_dialog.cc
    update_settings_dialog.h
    update_settings_dialog.ui)

list(APPEND SOURCE_CONSOLE_RESOURCES resources/console.qrc)

source_group("" FILES ${SOURCE_CONSOLE})
source_group(moc FILES ${SOURCE_CONSOLE_MOC})
source_group(resources FILES ${SOURCE_CONSOLE_RESOURCES})

if (WIN32)
    set(CONSOLE_PLATFORM_LIBS
        avrt
        crypt32
        dbghelp
        dwmapi
        imm32
        iphlpapi
        netapi32
        shlwapi
        userenv
        uxtheme
        version
        winmm
        wtsapi32)
endif()

if (APPLE)
    set(CONSOLE_PLATFORM_LIBS ${COREAUDIO_LIB} ${AUDIOTOOLBOX_LIB} portaudio ICU::uc ICU::dt)
    set(aspia_console_ICON ${PROJECT_SOURCE_DIR}/source/console/resources/main.icns)
    set(aspia_console_PLIST ${PROJECT_SOURCE_DIR}/source/console/Info.plist)

    set_source_files_properties(${aspia_console_ICON} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
endif()

if (LINUX)
    set(CONSOLE_PLATFORM_LIBS stdc++fs ${XFIXES_LIB} ICU::uc ICU::dt)
endif()

add_executable(aspia_console MACOSX_BUNDLE
    ${aspia_console_ICON}
    ${SOURCE_CONSOLE}
    ${SOURCE_CONSOLE_RESOURCES})

if (APPLE)
    set_target_properties(aspia_console PROPERTIES OUTPUT_NAME "Aspia Console")
    set_target_properties(aspia_console PROPERTIES MACOSX_BUNDLE_INFO_PLIST ${aspia_console_PLIST})
    set_target_properties(aspia_console PROPERTIES MACOSX_BUNDLE_ICONFILE ${aspia_console_ICON})
endif()

if (WIN32)
    set_target_properties(aspia_console PROPERTIES WIN32_EXECUTABLE TRUE)
    set_target_properties(aspia_console PROPERTIES LINK_FLAGS "/MANIFEST:NO")
endif()

target_link_libraries(aspia_console
    aspia_base
    aspia_client_core
    aspia_common
    aspia_proto
    aspia_qt_base
    ${CONSOLE_PLATFORM_LIBS}
    ${QT_COMMON_LIBS}
    ${QT_PLATFORM_LIBS}
    ${THIRD_PARTY_LIBS})
set_property(TARGET aspia_console PROPERTY AUTOMOC ON)
set_property(TARGET aspia_console PROPERTY AUTOUIC ON)
set_property(TARGET aspia_console PROPERTY AUTORCC ON)
qt5_import_plugins(aspia_console
    INCLUDE ""
    EXCLUDE ""
    INCLUDE_BY_TYPE ""
    EXCLUDE_BY_TYPE imageformats)

if(Qt5LinguistTools_FOUND)
    # Get the list of translation files.
    file(GLOB CONSOLE_TS_FILES translations/*.ts)
    add_translations(aspia_console QRC_FILE "translations/console_translations.qrc" TS_FILES ${CONSOLE_TS_FILES})

    # Get the list of files containing messages.
    file(GLOB_RECURSE CONSOLE_TR_SOURCES
        ${PROJECT_SOURCE_DIR}/source/console/*.cc
        ${PROJECT_SOURCE_DIR}/source/console/*.cpp
        ${PROJECT_SOURCE_DIR}/source/console/*.h
        ${PROJECT_SOURCE_DIR}/source/console/*.ui)

    # This shared widget is translated by both applications, not a separate catalog.
    list(APPEND CONSOLE_TR_SOURCES
        ${PROJECT_SOURCE_DIR}/source/qt_base/shadow_copies_widget.cc
        ${PROJECT_SOURCE_DIR}/source/qt_base/shadow_copies_widget.h)
    create_translation(TS_CONSOLE_UPDATE ${CONSOLE_TR_SOURCES} ${CONSOLE_TS_FILES})
    add_custom_target(aspia_console_ts_update DEPENDS ${TS_CONSOLE_UPDATE})
endif()

add_executable(aspia_inventory_report_tests inventory_report.cc inventory_report_unittest.cc
    inventory_cache_unittest.cc
    ../client/client_config.cc ../client/router_config.cc)
target_link_libraries(aspia_inventory_report_tests PRIVATE aspia_base aspia_proto
    Qt5::Core GTest::gtest_main ${THIRD_PARTY_LIBS})
add_test(NAME aspia_inventory_report_tests COMMAND aspia_inventory_report_tests)

add_executable(aspia_diagnostic_report_tests diagnostic_report.cc diagnostic_report_unittest.cc)
target_link_libraries(aspia_diagnostic_report_tests PRIVATE aspia_proto Qt5::Core GTest::gtest_main)
add_test(NAME aspia_diagnostic_report_tests COMMAND aspia_diagnostic_report_tests)

add_executable(aspia_monitoring_model_tests monitoring_model.cc monitoring_model_unittest.cc
    monitoring_report.cc monitoring_report_unittest.cc inventory_report.cc
    ../client/client_config.cc ../client/router_config.cc)
target_link_libraries(aspia_monitoring_model_tests PRIVATE aspia_proto aspia_base
    Qt5::Core GTest::gtest_main ${THIRD_PARTY_LIBS})
add_test(NAME aspia_monitoring_model_tests COMMAND aspia_monitoring_model_tests)

add_executable(aspia_network_resources_tests network_resources_model.cc network_resources_model_unittest.cc
    inventory_report.cc ../client/client_config.cc ../client/router_config.cc)
target_link_libraries(aspia_network_resources_tests PRIVATE aspia_proto aspia_base
    Qt5::Core Qt5::Network GTest::gtest_main ${THIRD_PARTY_LIBS})
add_test(NAME aspia_network_resources_tests COMMAND aspia_network_resources_tests)

add_executable(aspia_computer_visual_tests computer_visual_unittest.cc network_plot_unittest.cc)
target_link_libraries(aspia_computer_visual_tests PRIVATE aspia_proto Qt5::Widgets GTest::gtest)
add_test(NAME aspia_computer_visual_tests COMMAND aspia_computer_visual_tests)
if(NOT WIN32)
    set_tests_properties(aspia_computer_visual_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

add_executable(aspia_monitoring_controller_tests monitoring_controller.cc monitoring_controller.h
    monitoring_request.h monitoring_model.cc monitoring_controller_unittest.cc
    ../client/client_config.cc ../client/router_config.cc)
set_target_properties(aspia_monitoring_controller_tests PROPERTIES AUTOMOC ON)
target_link_libraries(aspia_monitoring_controller_tests PRIVATE aspia_proto aspia_base
    Qt5::Core Qt5::Network GTest::gtest ${THIRD_PARTY_LIBS})
add_test(NAME aspia_monitoring_controller_tests COMMAND aspia_monitoring_controller_tests)

add_executable(aspia_network_diagnostics_tests network_diagnostics_model.cc network_diagnostics_model_unittest.cc
    inventory_report.cc ../client/client_config.cc ../client/router_config.cc)
target_link_libraries(aspia_network_diagnostics_tests PRIVATE aspia_proto aspia_base
    Qt5::Core Qt5::Gui Qt5::Network GTest::gtest_main ${THIRD_PARTY_LIBS})
add_test(NAME aspia_network_diagnostics_tests COMMAND aspia_network_diagnostics_tests)
