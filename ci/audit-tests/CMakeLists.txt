# Audit storage and report logic without the full desktop/video dependency tree.
cmake_minimum_required(VERSION 3.21)
project(aspia_audit_inventory_tests LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Protobuf REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(Qt5 REQUIRED COMPONENTS Core Widgets Network)
find_package(OpenSSL REQUIRED)
find_package(GTest REQUIRED)
find_path(ASIO_INCLUDE_DIR asio/ip/tcp.hpp REQUIRED)
# Match the real desktop build so this gate also catches QStringBuilder and
# implicit Qt conversion errors instead of accepting a looser translation unit.
add_compile_definitions(QT_NO_CAST_TO_ASCII QT_NO_CAST_FROM_BYTEARRAY
    QT_USE_QSTRINGBUILDER ASIO_STANDALONE ASIO_NO_DEPRECATED)
get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

# Exercise the same include scanner as the production Console. qt5_wrap_ui alone
# cannot detect a handwritten ui_*.h being mistaken for a generated form header.
# Build only console_autouic_probe_autogen: no Console C++ or video dependencies.
file(GLOB CONSOLE_UIC_SCAN CONFIGURE_DEPENDS
    "${ROOT}/source/console/*.cc"
    "${ROOT}/source/console/*.cpp"
    "${ROOT}/source/console/*.h"
    "${ROOT}/source/console/*.hpp")
add_library(console_autouic_probe OBJECT ${CONSOLE_UIC_SCAN})
set_target_properties(console_autouic_probe PROPERTIES
    EXCLUDE_FROM_ALL TRUE
    AUTOMOC OFF
    AUTOUIC ON
    AUTORCC OFF
    AUTOUIC_SEARCH_PATHS "${ROOT}/source/console")
target_link_libraries(console_autouic_probe PRIVATE Qt5::Widgets)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/proto")
set(PROTO_SOURCES)
set(PROTO_NAMES common desktop address_book system_info session_audit inventory network_diagnostics shadow_copies
    host_internal key_exchange router_common router_admin desktop_extensions desktop_internal
    relay_peer router_peer router_relay task_manager text_chat file_transfer)
set(PROTO_INPUTS)
foreach(NAME IN LISTS PROTO_NAMES)
    list(APPEND PROTO_INPUTS "${ROOT}/source/proto/${NAME}.proto")
endforeach()
foreach(NAME IN LISTS PROTO_NAMES)
    add_custom_command(
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/proto/${NAME}.pb.cc" "${CMAKE_CURRENT_BINARY_DIR}/proto/${NAME}.pb.h"
        COMMAND protobuf::protoc "--cpp_out=${CMAKE_CURRENT_BINARY_DIR}/proto" "-I${ROOT}/source/proto" "${ROOT}/source/proto/${NAME}.proto"
        DEPENDS ${PROTO_INPUTS}
        VERBATIM)
    list(APPEND PROTO_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/proto/${NAME}.pb.cc")
endforeach()
add_executable(audit_inventory_tests
    ${PROTO_SOURCES}
    ${ROOT}/source/common/session_audit_store.cc
    ${ROOT}/source/common/session_audit_store_unittest.cc
    ${ROOT}/source/common/router_authorization_unittest.cc
    ${ROOT}/source/common/host_preferences_unittest.cc
    ${ROOT}/source/common/shadow_copies_policy_unittest.cc
    ${ROOT}/source/host/update_control.cc
    ${ROOT}/source/host/update_control_unittest.cc
    ${ROOT}/source/common/inventory_store.cc
    ${ROOT}/source/common/inventory_store_unittest.cc
    ${ROOT}/source/client/ui/router_manager/session_audit_helpers.cc
    ${ROOT}/source/client/session_audit_helpers_unittest.cc
    ${ROOT}/source/console/inventory_report.cc
    ${ROOT}/source/console/inventory_report_unittest.cc
    ${ROOT}/source/console/inventory_cache_unittest.cc
    ${ROOT}/source/console/diagnostic_report.cc
    ${ROOT}/source/console/diagnostic_report_unittest.cc
    ${ROOT}/source/console/network_diagnostics_model.cc
    ${ROOT}/source/console/network_diagnostics_model_unittest.cc
    ${ROOT}/source/console/network_resources_model.cc
    ${ROOT}/source/console/network_resources_model_unittest.cc
    ${ROOT}/source/console/network_plot_unittest.cc
    ${ROOT}/source/console/monitoring_model.cc
    ${ROOT}/source/console/monitoring_model_unittest.cc
    ${ROOT}/source/console/monitoring_report.cc
    ${ROOT}/source/console/monitoring_report_unittest.cc
    ${ROOT}/source/client/client_config.cc
    ${ROOT}/source/client/router_config.cc
    ${ROOT}/source/base/crypto/secure_memory.cc)
target_include_directories(audit_inventory_tests PRIVATE "${ROOT}/source" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(audit_inventory_tests PRIVATE protobuf::libprotobuf-lite SQLite::SQLite3 Qt5::Core Qt5::Gui Qt5::Network OpenSSL::Crypto GTest::gtest_main)
enable_testing()
add_test(NAME audit_inventory_tests COMMAND audit_inventory_tests)

add_executable(frozen_tree_column_tests ${ROOT}/ci/frozen-tree-column-test.cc)
target_include_directories(frozen_tree_column_tests PRIVATE "${ROOT}/source")
target_link_libraries(frozen_tree_column_tests PRIVATE Qt5::Widgets)
add_test(NAME frozen_tree_column_tests COMMAND frozen_tree_column_tests)
set_tests_properties(frozen_tree_column_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Compile both new UI surfaces, their moc output and the transport plumbing on
# Linux before spending time on Windows dependencies. Native input/OLE and the
# Host collector still need the full Windows build and interactive acceptance.
add_library(audit_widget_syntax OBJECT
    ${ROOT}/source/client/ui/router_manager/session_audit_widget.cc
    ${ROOT}/source/client/ui/router_manager/session_audit_widget.h
    ${ROOT}/source/console/inventory_dialog.cc
    ${ROOT}/source/console/cleanup_request.cc
    ${ROOT}/source/console/cleanup_request.h
    ${ROOT}/source/console/network_diagnostics_request.cc
    ${ROOT}/source/console/network_diagnostics_request.h
    ${ROOT}/source/console/network_diagnostics_widget.cc
    ${ROOT}/source/console/network_diagnostics_widget.h
    ${ROOT}/source/console/host_update_request.cc
    ${ROOT}/source/console/host_update_request.h
    ${ROOT}/source/host/network_diagnostics_collector.cc
    ${ROOT}/source/host/network_diagnostics_windows.cc
    ${ROOT}/source/host/update_control.cc
    ${ROOT}/source/host/shadow_copies_collector.cc
    ${ROOT}/source/host/shadow_copies_windows.cc
    ${ROOT}/source/host/ui/shadow_copies_dialog.cc
    ${ROOT}/source/host/ui/shadow_copies_dialog.h
    ${ROOT}/source/console/shadow_copies_request.cc
    ${ROOT}/source/console/shadow_copies_request.h
    ${ROOT}/source/console/shadow_copies_pane.cc
    ${ROOT}/source/qt_base/shadow_copies_widget.cc
    ${ROOT}/source/qt_base/shadow_copies_local.cc
    ${ROOT}/source/qt_base/shadow_copies_widget.h
    ${ROOT}/source/console/network_resources_request.cc
    ${ROOT}/source/console/network_resources_request.h
    ${ROOT}/source/console/network_resources_widget.cc
    ${ROOT}/source/console/network_resources_widget.h
    ${ROOT}/source/console/network_resources_model.cc
    ${ROOT}/source/host/network_resources_collector.cc
    ${ROOT}/source/host/network_resources_windows.cc
    ${ROOT}/source/console/diagnostic_request.cc
    ${ROOT}/source/console/diagnostic_request.h
    ${ROOT}/source/console/diagnostic_widget.cc
    ${ROOT}/source/console/host_preferences_dialog.cc
    ${ROOT}/source/console/diagnostic_widget.h
    ${ROOT}/source/host/diagnostic_collector.cc
    ${ROOT}/source/host/client_session_system_info.cc
    ${ROOT}/source/host/host_preferences_service.cc
    ${ROOT}/source/console/inventory_dialog.h
    ${ROOT}/source/client/router.cc
    ${ROOT}/source/client/router_proxy.cc
    ${ROOT}/source/client/router_window_proxy.cc
    ${ROOT}/source/base/peer/relay_peer.cc
    ${ROOT}/source/host/client_session.cc
    ${ROOT}/source/router/session_client.cc
    ${ROOT}/source/router/session_host.cc
    ${ROOT}/source/router/session_admin.cc
    ${ROOT}/source/host/router_controller.cc
    ${ROOT}/source/base/peer/server_authenticator.cc
    ${ROOT}/source/base/peer/server_authenticator_manager.cc
    ${ROOT}/source/host/monitor_service.cc
    ${ROOT}/source/host/monitor_storage_win.cc
    ${ROOT}/source/host/cleanup_service.cc
    ${ROOT}/source/host/cleanup_windows.cc
    ${ROOT}/source/console/monitoring_request.cc
    ${ROOT}/source/console/monitoring_request.h
    ${ROOT}/source/console/monitoring_controller.cc
    ${ROOT}/source/console/monitoring_controller.h
    ${ROOT}/source/console/monitoring_widget.cc
    ${ROOT}/source/console/monitoring_widget.h
    ${ROOT}/source/console/monitoring_model.cc)
target_sources(audit_widget_syntax PRIVATE ${ROOT}/source/console/monitoring_archive.cc)
set_target_properties(audit_widget_syntax PROPERTIES AUTOMOC ON)
target_include_directories(audit_widget_syntax PRIVATE "${ROOT}/source" "${CMAKE_CURRENT_BINARY_DIR}" "${ASIO_INCLUDE_DIR}")
target_link_libraries(audit_widget_syntax PRIVATE Qt5::Widgets Qt5::Network protobuf::libprotobuf-lite OpenSSL::Crypto)
add_dependencies(audit_widget_syntax audit_inventory_tests)

# Standalone connection UX: cheap local/Ubuntu gates before the Windows package jobs.
add_executable(recent_connections_tests ${ROOT}/ci/recent-connections-test.cc)
target_include_directories(recent_connections_tests PRIVATE "${ROOT}/source")
add_test(NAME recent_connections_tests COMMAND recent_connections_tests)
add_executable(saved_connections_tests ${ROOT}/source/client/recent_connections_settings_unittest.cc)
target_include_directories(saved_connections_tests PRIVATE "${ROOT}/source")
target_link_libraries(saved_connections_tests PRIVATE Qt5::Core GTest::gtest_main)
add_test(NAME saved_connections_tests COMMAND saved_connections_tests)

qt5_wrap_ui(CLIENT_UI_HEADERS
    ${ROOT}/source/client/ui/client_window.ui
    ${ROOT}/source/client/ui/client_settings_dialog.ui
    ${ROOT}/source/client/ui/authorization_dialog.ui
    ${ROOT}/source/client/ui/update_settings_dialog.ui)
add_library(client_connection_syntax OBJECT
    ${CLIENT_UI_HEADERS}
    ${ROOT}/source/client/ui/client_window.cc
    ${ROOT}/source/client/ui/client_window.h
    ${ROOT}/source/client/ui/session_window.cc
    ${ROOT}/source/client/ui/session_window.h
    ${ROOT}/source/client/ui/client_settings.cc)
set_target_properties(client_connection_syntax PROPERTIES AUTOMOC ON)
target_include_directories(client_connection_syntax PRIVATE "${ROOT}/source"
    "${CMAKE_CURRENT_BINARY_DIR}" "${ASIO_INCLUDE_DIR}")
target_link_libraries(client_connection_syntax PRIVATE Qt5::Widgets protobuf::libprotobuf-lite OpenSSL::Crypto)
add_dependencies(client_connection_syntax audit_inventory_tests)

add_executable(diagnostic_policy_tests ${ROOT}/ci/diagnostic-policy-test.cc)
target_include_directories(diagnostic_policy_tests PRIVATE "${ROOT}/source")
add_test(NAME diagnostic_policy_tests COMMAND diagnostic_policy_tests)

# Keep Console headers separate: Host also has main_window.ui, and Client has
# its own update_settings_dialog.ui. Sharing output names silently tests the wrong form.
function(diagnostic_audit_ui output)
    set(CMAKE_CURRENT_BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/diagnostic-ui")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    qt5_wrap_ui(headers ${ARGN})
    set(${output} ${headers} PARENT_SCOPE)
endfunction()
file(GLOB CONSOLE_UI "${ROOT}/source/console/*.ui")
diagnostic_audit_ui(DIAGNOSTIC_UI_HEADERS ${CONSOLE_UI}
    ${ROOT}/source/host/ui/config_dialog.ui
    ${ROOT}/source/host/ui/change_password_dialog.ui
    ${ROOT}/source/host/ui/check_password_dialog.ui
    ${ROOT}/source/host/ui/user_dialog.ui)
add_library(diagnostic_ui_syntax OBJECT ${DIAGNOSTIC_UI_HEADERS}
    ${ROOT}/source/console/address_book_tab.cc
    ${ROOT}/source/console/address_book_tab.h
    ${ROOT}/source/console/main_window.cc
    ${ROOT}/source/console/main_window.h
    ${ROOT}/source/console/computer_item.cc
    ${ROOT}/source/host/ui/config_dialog.cc
    ${ROOT}/source/host/ui/settings_util.cc
    ${ROOT}/source/host/ui/config_dialog.h
    ${ROOT}/source/host/ui/user_dialog.cc
    ${ROOT}/source/host/ui/user_dialog.h)
set_target_properties(diagnostic_ui_syntax PROPERTIES AUTOMOC ON)
target_include_directories(diagnostic_ui_syntax PRIVATE "${ROOT}/source"
    "${CMAKE_CURRENT_BINARY_DIR}/diagnostic-ui" "${CMAKE_CURRENT_BINARY_DIR}" "${ASIO_INCLUDE_DIR}")
target_link_libraries(diagnostic_ui_syntax PRIVATE Qt5::Widgets protobuf::libprotobuf-lite OpenSSL::Crypto)
add_dependencies(diagnostic_ui_syntax audit_inventory_tests)

add_executable(monitor_journal_tests ${ROOT}/source/common/monitor_journal.cc ${ROOT}/source/common/monitor_journal_unittest.cc)
target_include_directories(monitor_journal_tests PRIVATE "${ROOT}/source")
target_link_libraries(monitor_journal_tests PRIVATE Qt5::Core GTest::gtest_main)
add_test(NAME monitor_journal_tests COMMAND monitor_journal_tests)
add_executable(monitor_clock_tests ${ROOT}/ci/monitor-clock-test.cc)
target_include_directories(monitor_clock_tests PRIVATE "${ROOT}/source")
add_executable(monitor_timeline_tests ${ROOT}/ci/monitor-timeline-test.cc)
target_include_directories(monitor_timeline_tests PRIVATE "${ROOT}/source")
add_test(NAME monitor_timeline_tests COMMAND monitor_timeline_tests)
add_test(NAME monitor_clock_tests COMMAND monitor_clock_tests)
add_executable(log_retention_tests ${ROOT}/ci/log-retention-test.cc)
target_include_directories(log_retention_tests PRIVATE "${ROOT}/source")
add_test(NAME log_retention_tests COMMAND log_retention_tests)
add_executable(cleanup_policy_tests ${ROOT}/ci/cleanup-policy-test.cc)
target_include_directories(cleanup_policy_tests PRIVATE "${ROOT}/source")
add_test(NAME cleanup_policy_tests COMMAND cleanup_policy_tests)

add_executable(computer_visual_tests ${ROOT}/source/console/computer_visual_unittest.cc)
target_include_directories(computer_visual_tests PRIVATE "${ROOT}/source" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(computer_visual_tests PRIVATE Qt5::Widgets protobuf::libprotobuf-lite GTest::gtest)
add_dependencies(computer_visual_tests audit_inventory_tests)
add_test(NAME computer_visual_tests COMMAND computer_visual_tests)
set_tests_properties(computer_visual_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(monitoring_controller_tests ${PROTO_SOURCES}
    ${ROOT}/source/console/monitoring_controller.cc ${ROOT}/source/console/monitoring_controller.h
    ${ROOT}/source/console/monitoring_request.h ${ROOT}/source/console/monitoring_model.cc
    ${ROOT}/source/console/monitoring_controller_unittest.cc
    ${ROOT}/source/client/client_config.cc ${ROOT}/source/client/router_config.cc
    ${ROOT}/source/base/crypto/secure_memory.cc)
set_target_properties(monitoring_controller_tests PROPERTIES AUTOMOC ON)
target_include_directories(monitoring_controller_tests PRIVATE "${ROOT}/source" "${CMAKE_CURRENT_BINARY_DIR}" "${ASIO_INCLUDE_DIR}")
target_link_libraries(monitoring_controller_tests PRIVATE protobuf::libprotobuf-lite Qt5::Core
    Qt5::Network OpenSSL::Crypto GTest::gtest)
add_dependencies(monitoring_controller_tests audit_inventory_tests)
add_test(NAME monitoring_controller_tests COMMAND monitoring_controller_tests)

add_executable(network_diagnostics_policy_tests ${ROOT}/ci/network-diagnostics-policy-test.cc)
target_include_directories(network_diagnostics_policy_tests PRIVATE "${ROOT}/source")
add_test(NAME network_diagnostics_policy_tests COMMAND network_diagnostics_policy_tests)

add_executable(shadow_copies_widget_tests
    ${CMAKE_CURRENT_BINARY_DIR}/proto/shadow_copies.pb.cc
    ${ROOT}/source/qt_base/shadow_copies_widget.cc
    ${ROOT}/source/qt_base/shadow_copies_local.cc
    ${ROOT}/source/qt_base/shadow_copies_widget.h
    ${ROOT}/source/qt_base/shadow_copies_widget_unittest.cc)
set_target_properties(shadow_copies_widget_tests PROPERTIES AUTOMOC ON)
target_include_directories(shadow_copies_widget_tests PRIVATE "${ROOT}/source" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(shadow_copies_widget_tests PRIVATE Qt5::Widgets protobuf::libprotobuf-lite GTest::gtest)
add_test(NAME shadow_copies_widget_tests COMMAND shadow_copies_widget_tests)
set_tests_properties(shadow_copies_widget_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(disk_review_window_tests
    ${ROOT}/source/host/ui/disk_review_window.cc
    ${ROOT}/source/host/ui/disk_review_window_unittest.cc)
target_include_directories(disk_review_window_tests PRIVATE "${ROOT}/source")
target_link_libraries(disk_review_window_tests PRIVATE Qt5::Widgets GTest::gtest)
add_test(NAME disk_review_window_tests COMMAND disk_review_window_tests)
set_tests_properties(disk_review_window_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(remote_journal_tests
    ${CMAKE_CURRENT_BINARY_DIR}/proto/system_info.pb.cc
    ${CMAKE_CURRENT_BINARY_DIR}/proto/inventory.pb.cc
    ${CMAKE_CURRENT_BINARY_DIR}/proto/network_diagnostics.pb.cc
    ${CMAKE_CURRENT_BINARY_DIR}/proto/shadow_copies.pb.cc
    ${ROOT}/ci/remote-journal-test.cc)
target_include_directories(remote_journal_tests PRIVATE "${ROOT}/source" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(remote_journal_tests PRIVATE Qt5::Widgets protobuf::libprotobuf-lite GTest::gtest)
add_dependencies(remote_journal_tests audit_inventory_tests)
add_test(NAME remote_journal_tests COMMAND remote_journal_tests)
set_tests_properties(remote_journal_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
