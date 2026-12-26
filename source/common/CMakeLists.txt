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

list(APPEND SOURCE_COMMON
    monitor_journal.cc
    monitor_journal.h
    clipboard.cc
    clipboard.h
    clipboard_file_transfer.cc
    clipboard_file_transfer.h
    clipboard_monitor.cc
    clipboard_monitor.h
    desktop_session_constants.cc
    desktop_session_constants.h
    file_depacketizer.cc
    file_depacketizer.h
    file_enumerator.h
    file_packet.h
    file_packetizer.cc
    file_packetizer.h
    file_platform_util.h
    file_task.cc
    file_task.h
    file_task_consumer.h
    file_task_consumer_proxy.cc
    file_task_consumer_proxy.h
    file_task_factory.cc
    file_task_factory.h
    file_task_producer.h
    file_task_producer_proxy.cc
    file_task_producer_proxy.h
    file_worker.cc
    file_worker.h
    file_worker_impl.cc
    file_worker_impl.h
    http_file_downloader.cc
    http_file_downloader.h
    keycode_converter.cc
    keycode_converter.h
    system_info_constants.cc
    system_info_constants.h
    update_checker.cc
    update_checker.h
    update_info.cc
    update_info.h)

if (WIN32)
    list(APPEND SOURCE_COMMON
        clipboard_win.cc
        clipboard_win.h
        clipboard_files_win.cc
        clipboard_files_win.h
        clipboard_content_win.cc
        clipboard_content_win.h
        file_enumerator_win.cc
        file_platform_util_win.cc)
endif()

if (LINUX)
    list(APPEND SOURCE_COMMON
        clipboard_x11.cc
        clipboard_x11.h
        file_platform_util_linux.cc)
endif()

if (APPLE)
    list(APPEND SOURCE_COMMON
        clipboard_mac.mm
        clipboard_mac.h
        file_platform_util_mac.mm)
endif()

if (UNIX)
    list(APPEND SOURCE_COMMON file_enumerator_fs.cc)
endif()

list(APPEND SOURCE_COMMON_UI
    ui/about_dialog.cc
    ui/about_dialog.h
    ui/about_dialog.ui
    ui/download_dialog.cc
    ui/download_dialog.h
    ui/download_dialog.ui
    ui/language_action.cc
    ui/language_action.h
    ui/session_type.cc
    ui/session_type.h
    ui/status_dialog.cc
    ui/status_dialog.h
    ui/status_dialog.ui
    ui/text_chat_incoming_message.cc
    ui/text_chat_incoming_message.h
    ui/text_chat_incoming_message.ui
    ui/text_chat_message.h
    ui/text_chat_outgoing_message.cc
    ui/text_chat_outgoing_message.h
    ui/text_chat_outgoing_message.ui
    ui/text_chat_status_message.cc
    ui/text_chat_status_message.h
    ui/text_chat_status_message.ui
    ui/text_chat_widget.cc
    ui/text_chat_widget.h
    ui/text_chat_widget.ui
    ui/update_dialog.cc
    ui/update_dialog.h
    ui/update_dialog.ui)

list(APPEND SOURCE_COMMON_RESOURCES resources/common.qrc)

source_group("" FILES ${SOURCE_COMMON})
source_group(ui FILES ${SOURCE_COMMON_UI})
source_group(resources FILES ${SOURCE_COMMON_RESOURCES})

if (WIN32)
    source_group(win FILES ${SOURCE_COMMON_WIN})
endif()

add_library(aspia_common STATIC
    ${SOURCE_COMMON}
    ${SOURCE_COMMON_UI}
    ${SOURCE_COMMON_WIN}
    ${SOURCE_COMMON_RESOURCES})
target_link_libraries(aspia_common PRIVATE
    aspia_base
    aspia_proto
    ${QT_COMMON_LIBS}
    ${QT_PLATFORM_LIBS}
    ${THIRD_PARTY_LIBS})
if (WIN32)
    target_link_libraries(aspia_common PRIVATE ole32 shell32 uuid)
endif()
set_property(TARGET aspia_common PROPERTY AUTOMOC ON)
set_property(TARGET aspia_common PROPERTY AUTOUIC ON)
set_property(TARGET aspia_common PROPERTY AUTORCC ON)

if(Qt5LinguistTools_FOUND)
    # Get the list of translation files.
    file(GLOB COMMON_TS_FILES translations/*.ts)
    add_translations(aspia_common QRC_FILE "translations/common_translations.qrc" TS_FILES ${COMMON_TS_FILES})

    # Get the list of files containing messages.
    file(GLOB_RECURSE COMMON_TR_SOURCES
        ${PROJECT_SOURCE_DIR}/source/common/*.cc
        ${PROJECT_SOURCE_DIR}/source/common/*.cpp
        ${PROJECT_SOURCE_DIR}/source/common/*.h
        ${PROJECT_SOURCE_DIR}/source/common/*.ui)

    create_translation(TS_COMMON_UPDATE ${COMMON_TR_SOURCES} ${COMMON_TS_FILES})
    add_custom_target(aspia_common_ts_update DEPENDS ${TS_COMMON_UPDATE})
endif()

# File about_dialog.cc contains macro __TIME__ containing the build time. To ensure that the time is
# updated with each build, we rebuild the file each time.
add_custom_target(build_time_updater
    COMMAND ${CMAKE_COMMAND} -E touch_nocreate ${PROJECT_SOURCE_DIR}/source/common/ui/about_dialog.cc)
add_dependencies(aspia_common build_time_updater)

add_executable(aspia_clipboard_tests clipboard_file_transfer_unittest.cc clipboard_content_unittest.cc
    ../client/input_event_filter.cc ../client/input_event_filter_unittest.cc
    update_info_unittest.cc)
target_link_libraries(aspia_clipboard_tests PRIVATE aspia_common GTest::gtest_main zstd::libzstd_static)
if (WIN32)
    target_sources(aspia_clipboard_tests PRIVATE clipboard_files_win_unittest.cc clipboard_content_win_unittest.cc)
    target_compile_definitions(aspia_clipboard_tests PRIVATE
        ASPIA_CLIPBOARD_PROBE_PATH="${PROJECT_SOURCE_DIR}/ops/update-server/host/Test-AspiaClipboard.ps1")
    target_link_libraries(aspia_clipboard_tests PRIVATE crypt32 iphlpapi ws2_32)
endif()
add_test(NAME aspia_clipboard_tests COMMAND aspia_clipboard_tests)

add_executable(aspia_audit_tests session_audit_store.cc session_audit_store_unittest.cc)
target_link_libraries(aspia_audit_tests PRIVATE aspia_proto
    ${Protobuf_LITE_LIBRARIES} unofficial::sqlite3::sqlite3 GTest::gtest_main)
add_test(NAME aspia_audit_tests COMMAND aspia_audit_tests)

add_executable(aspia_inventory_tests inventory_store.cc inventory_store_unittest.cc)
target_link_libraries(aspia_inventory_tests PRIVATE aspia_proto
    ${Protobuf_LITE_LIBRARIES} unofficial::sqlite3::sqlite3 GTest::gtest_main)
add_test(NAME aspia_inventory_tests COMMAND aspia_inventory_tests)

add_executable(aspia_monitor_journal_tests monitor_journal.cc monitor_journal_unittest.cc)
target_link_libraries(aspia_monitor_journal_tests PRIVATE Qt5::Core GTest::gtest_main)
add_test(NAME aspia_monitor_journal_tests COMMAND aspia_monitor_journal_tests)
add_executable(aspia_router_authorization_tests router_authorization_unittest.cc)
target_link_libraries(aspia_router_authorization_tests PRIVATE aspia_proto Qt5::Core GTest::gtest_main)
add_test(NAME aspia_router_authorization_tests COMMAND aspia_router_authorization_tests)
