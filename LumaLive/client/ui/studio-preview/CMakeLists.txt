cmake_minimum_required(VERSION 3.24)
# Build the real preview client independently of the full server/AI dependency
# graph. This also works as a subdirectory of the original LumaLive project.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(LumaLivePreview LANGUAGES CXX)
  enable_testing()
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
  add_compile_definitions($<$<CONFIG:Debug>:_ITERATOR_DEBUG_LEVEL=0> $<$<CONFIG:Debug>:NDEBUG>)
  add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  add_subdirectory(../../media-pipeline media-pipeline)
  add_subdirectory(../../../shared shared)
  add_subdirectory(../../account account)
  add_subdirectory(../../../server/auth auth-server)
  add_executable(luma_auth_server ../../../apps/luma-auth-server/src/main.cpp)
  target_link_libraries(luma_auth_server PRIVATE luma_auth)
  get_filename_component(_preview_webrtc_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/webrtc" ABSOLUTE)
  set(LUMALIVE_WEBRTC_SDK_ROOT "${_preview_webrtc_root}" CACHE PATH "Bundled WebRTC SDK root")
  add_subdirectory(../../webrtc webrtc)
  add_subdirectory(../../signaling signaling)
  add_subdirectory(../../../server/signaling signaling-server)
  add_executable(luma_signaling_server ../../../apps/luma-server/src/main.cpp)
  target_link_libraries(luma_signaling_server PRIVATE luma_signaling)
  set(LUMA_PREVIEW_STANDALONE ON)
endif()
if(NOT WIN32)
  message(FATAL_ERROR "The studio preview uses Windows Media Foundation.")
endif()
add_library(luma_studio_preview STATIC src/StudioPreview.cpp src/MeetingPreview.cpp src/UiAccessibility.cpp src/AccountPanel.cpp)
target_include_directories(luma_studio_preview PUBLIC include)
target_compile_features(luma_studio_preview PUBLIC cxx_std_20)
target_compile_options(luma_studio_preview PRIVATE /utf-8 /W4 /permissive-)
target_link_libraries(luma_studio_preview PUBLIC luma_client_media_pipeline PRIVATE user32 gdi32 comctl32 comdlg32 mfplay mfplat mfuuid ole32 winmm dwmapi winhttp)
target_link_libraries(luma_studio_preview PUBLIC luma_client_webrtc luma_client_signaling)
target_link_libraries(luma_studio_preview PRIVATE luma_client_account)
if(LUMA_PREVIEW_STANDALONE)
  enable_language(RC)
  add_executable(luma_studio WIN32 src/main.cpp assets/app.rc)
  target_include_directories(luma_studio PRIVATE assets)
  target_link_libraries(luma_studio PRIVATE luma_studio_preview)
  # Render diagnostics are isolated from the shipping application's login gate.
  add_executable(luma_meeting_render_tests WIN32 tests/MeetingRenderMain.cpp)
  target_link_libraries(luma_meeting_render_tests PRIVATE luma_studio_preview)
endif()
add_executable(luma_preview_media_tests tests/PreviewMediaTests.cpp)
target_include_directories(luma_preview_media_tests PRIVATE include)
target_link_libraries(luma_preview_media_tests PRIVATE luma_client_media_pipeline)
add_test(NAME luma_preview_media_tests COMMAND luma_preview_media_tests)
add_executable(luma_preview_call_tests tests/PreviewCallTests.cpp)
target_compile_options(luma_preview_call_tests PRIVATE /utf-8)
target_include_directories(luma_preview_call_tests PRIVATE include)
target_link_libraries(luma_preview_call_tests PRIVATE luma_client_webrtc luma_client_signaling luma_client_media_pipeline luma_signaling ole32 crypt32 ws2_32)
add_test(NAME luma_preview_call_tests COMMAND luma_preview_call_tests)
set_tests_properties(luma_preview_call_tests PROPERTIES TIMEOUT 60)

# Manual local trial and two-process UI verification only. Never shipped in the client.
if(LUMA_PREVIEW_STANDALONE)
  # Explicit local diagnostic only. Never run against a live endpoint from CTest.
  add_executable(luma_account_connection_probe EXCLUDE_FROM_ALL tests/LocalAccountConnectionProbe.cpp)
  target_link_libraries(luma_account_connection_probe PRIVATE luma_client_account)
  target_compile_options(luma_account_connection_probe PRIVATE /utf-8)
  add_executable(luma_contact_pair_fixture EXCLUDE_FROM_ALL tests/ContactPairFixture.cpp)
  target_compile_options(luma_contact_pair_fixture PRIVATE /utf-8)
  target_link_libraries(luma_contact_pair_fixture PRIVATE luma_client_account luma_auth luma_signaling ws2_32)
endif()

add_executable(luma_contact_call_tests tests/ContactCallTests.cpp)
target_include_directories(luma_contact_call_tests PRIVATE include)
target_compile_options(luma_contact_call_tests PRIVATE /utf-8)
target_link_libraries(luma_contact_call_tests PRIVATE luma_client_account luma_auth
    luma_client_webrtc luma_client_signaling luma_client_media_pipeline luma_signaling ole32 crypt32 ws2_32)
add_test(NAME luma_contact_call_tests COMMAND luma_contact_call_tests)
set_tests_properties(luma_contact_call_tests PROPERTIES TIMEOUT 45)

# Real call/meeting controllers and signaling, with a test-only native RTC
# implementation that records Initialize config without contacting ICE servers.
add_executable(luma_preview_rtc_config_tests tests/PreviewRtcConfigTests.cpp)
target_compile_options(luma_preview_rtc_config_tests PRIVATE /utf-8)
target_include_directories(luma_preview_rtc_config_tests PRIVATE
  include ../../webrtc/include ../../media-pipeline/include)
target_link_libraries(luma_preview_rtc_config_tests PRIVATE luma_client_signaling luma_signaling crypt32 ole32 ws2_32)
add_test(NAME luma_preview_rtc_config_tests COMMAND luma_preview_rtc_config_tests)
set_tests_properties(luma_preview_rtc_config_tests PROPERTIES TIMEOUT 30)

add_executable(luma_file_playback_tests tests/FilePlaybackTests.cpp)
target_compile_options(luma_file_playback_tests PRIVATE /utf-8)
target_link_libraries(luma_file_playback_tests PRIVATE mfplay mfplat mfuuid ole32 user32)

add_executable(luma_signaling_shutdown_tests tests/SignalingShutdownTests.cpp)
target_link_libraries(luma_signaling_shutdown_tests PRIVATE luma_signaling ws2_32)
add_test(NAME luma_signaling_shutdown_tests COMMAND luma_signaling_shutdown_tests)
set_tests_properties(luma_signaling_shutdown_tests PROPERTIES TIMEOUT 10)

add_executable(luma_screen_capture_tests tests/ScreenCaptureTests.cpp)
target_link_libraries(luma_screen_capture_tests PRIVATE luma_client_media_pipeline)
add_test(NAME luma_screen_capture_tests COMMAND luma_screen_capture_tests)
set_tests_properties(luma_screen_capture_tests PROPERTIES TIMEOUT 10 SKIP_RETURN_CODE 77)

add_executable(luma_meeting_signaling_tests tests/MeetingSignalingTests.cpp)
target_link_libraries(luma_meeting_signaling_tests PRIVATE luma_signaling luma_client_signaling)
add_test(NAME luma_meeting_signaling_tests COMMAND luma_meeting_signaling_tests)
set_tests_properties(luma_meeting_signaling_tests PROPERTIES TIMEOUT 20)

add_executable(luma_meeting_session_tests tests/MeetingSessionTests.cpp)
target_include_directories(luma_meeting_session_tests PRIVATE include)
target_link_libraries(luma_meeting_session_tests PRIVATE luma_signaling luma_client_signaling)
add_test(NAME luma_meeting_session_tests COMMAND luma_meeting_session_tests)
set_tests_properties(luma_meeting_session_tests PROPERTIES TIMEOUT 20)

add_executable(luma_meeting_media_tests tests/MeetingMediaTests.cpp)
target_compile_options(luma_meeting_media_tests PRIVATE /utf-8)
target_compile_definitions(luma_meeting_media_tests PRIVATE LUMA_MEETING_TEST_HOOKS)
target_include_directories(luma_meeting_media_tests PRIVATE include)
target_link_libraries(luma_meeting_media_tests PRIVATE luma_signaling luma_client_signaling luma_client_webrtc ole32 crypt32 ws2_32)
add_test(NAME luma_meeting_media_tests COMMAND luma_meeting_media_tests)
set_tests_properties(luma_meeting_media_tests PROPERTIES TIMEOUT 45)

add_executable(luma_meeting_audio_mixer_tests tests/MeetingAudioMixerTests.cpp)
target_include_directories(luma_meeting_audio_mixer_tests PRIVATE include)
target_link_libraries(luma_meeting_audio_mixer_tests PRIVATE luma_client_media_pipeline)
add_test(NAME luma_meeting_audio_mixer_tests COMMAND luma_meeting_audio_mixer_tests)

# Manual visual QA helper with real signaling participants.
add_executable(luma_meeting_ui_fixture tests/MeetingUiFixture.cpp)
target_include_directories(luma_meeting_ui_fixture PRIVATE include)
target_link_libraries(luma_meeting_ui_fixture PRIVATE luma_signaling luma_client_signaling)

add_executable(luma_meeting_speaker_tests tests/MeetingSpeakerTests.cpp)
target_include_directories(luma_meeting_speaker_tests PRIVATE include)
target_compile_features(luma_meeting_speaker_tests PRIVATE cxx_std_20)
add_test(NAME luma_meeting_speaker_tests COMMAND luma_meeting_speaker_tests)

add_executable(luma_session_ai_tests tests/SessionAiTests.cpp)
target_include_directories(luma_session_ai_tests PRIVATE include)
target_compile_features(luma_session_ai_tests PRIVATE cxx_std_20)
target_link_libraries(luma_session_ai_tests PRIVATE luma_client_media_pipeline winhttp)
add_test(NAME luma_session_ai_tests COMMAND luma_session_ai_tests)
set_tests_properties(luma_session_ai_tests PROPERTIES TIMEOUT 15)

add_executable(luma_session_ai_gateway_tests tests/SessionAiGatewayTests.cpp)
target_include_directories(luma_session_ai_gateway_tests PRIVATE include)
target_compile_features(luma_session_ai_gateway_tests PRIVATE cxx_std_20)
target_link_libraries(luma_session_ai_gateway_tests PRIVATE luma_client_media_pipeline winhttp)

# A standalone, offline layout sample. Never link sample content into Studio.
if(LUMA_PREVIEW_STANDALONE)
  add_executable(luma_caption_preview WIN32 tests/CaptionPreview.cpp)
  target_include_directories(luma_caption_preview PRIVATE include)
  target_compile_options(luma_caption_preview PRIVATE /utf-8)
  target_link_libraries(luma_caption_preview PRIVATE user32 gdi32 luma_client_media_pipeline winhttp)
endif()

add_executable(luma_caption_overlay_tests tests/CaptionOverlayTests.cpp)
target_compile_options(luma_caption_overlay_tests PRIVATE /utf-8)
target_include_directories(luma_caption_overlay_tests PRIVATE include)
target_link_libraries(luma_caption_overlay_tests PRIVATE user32 gdi32)
add_test(NAME luma_caption_overlay_tests COMMAND luma_caption_overlay_tests)

add_executable(luma_ui_locale_tests tests/UiLocaleTests.cpp)
target_include_directories(luma_ui_locale_tests PRIVATE include)
add_test(NAME luma_ui_locale_tests COMMAND luma_ui_locale_tests)

add_executable(luma_ui_accessibility_tests tests/UiAccessibilityTests.cpp src/UiAccessibility.cpp)
target_include_directories(luma_ui_accessibility_tests PRIVATE include)
target_link_libraries(luma_ui_accessibility_tests PRIVATE ole32 oleacc oleaut32 user32 comctl32)
add_test(NAME luma_ui_accessibility_tests COMMAND luma_ui_accessibility_tests)

add_executable(luma_transcript_view_tests tests/TranscriptViewTests.cpp)
target_include_directories(luma_transcript_view_tests PRIVATE include)
target_link_libraries(luma_transcript_view_tests PRIVATE user32 gdi32 comctl32)
add_test(NAME luma_transcript_view_tests COMMAND luma_transcript_view_tests)
add_executable(luma_transcript_panel_tests tests/TranscriptPanelTests.cpp)
target_link_libraries(luma_transcript_panel_tests PRIVATE luma_studio_preview)
target_compile_options(luma_transcript_panel_tests PRIVATE /utf-8)
add_test(NAME luma_transcript_panel_tests COMMAND luma_transcript_panel_tests)
set_tests_properties(luma_transcript_panel_tests PROPERTIES TIMEOUT 20)

# Optional memory-error verification of reentrant native window destruction.
# Explicit target only: normal client builds need no sanitizer runtime.
if(MSVC)
  add_executable(luma_transcript_view_asan_tests EXCLUDE_FROM_ALL tests/TranscriptViewTests.cpp)
  target_include_directories(luma_transcript_view_asan_tests PRIVATE include)
  target_compile_options(luma_transcript_view_asan_tests PRIVATE /fsanitize=address /Zi)
  target_link_options(luma_transcript_view_asan_tests PRIVATE /DEBUG /INCREMENTAL:NO)
  target_link_libraries(luma_transcript_view_asan_tests PRIVATE user32 gdi32 comctl32)
endif()

# User-owned local AI settings and explicit session archives.
target_link_libraries(luma_studio_preview PRIVATE crypt32 ws2_32 shell32)
add_executable(luma_ai_provider_settings_tests tests/AiProviderSettingsTests.cpp)
target_include_directories(luma_ai_provider_settings_tests PRIVATE include)
target_compile_features(luma_ai_provider_settings_tests PRIVATE cxx_std_20)
target_compile_options(luma_ai_provider_settings_tests PRIVATE /utf-8)
target_link_libraries(luma_ai_provider_settings_tests PRIVATE crypt32 winhttp ole32)
add_test(NAME luma_ai_provider_settings_tests COMMAND luma_ai_provider_settings_tests)
add_executable(luma_session_export_folders_tests tests/SessionExportFoldersTests.cpp)
target_include_directories(luma_session_export_folders_tests PRIVATE include)
target_compile_features(luma_session_export_folders_tests PRIVATE cxx_std_20)
target_compile_options(luma_session_export_folders_tests PRIVATE /utf-8)
add_test(NAME luma_session_export_folders_tests COMMAND luma_session_export_folders_tests)
set_tests_properties(luma_session_export_folders_tests PROPERTIES TIMEOUT 10)

add_executable(luma_session_archive_tests tests/SessionArchiveTests.cpp)
target_include_directories(luma_session_archive_tests PRIVATE include)
target_compile_features(luma_session_archive_tests PRIVATE cxx_std_20)
target_compile_options(luma_session_archive_tests PRIVATE /utf-8)
target_link_libraries(luma_session_archive_tests PRIVATE ole32)
add_test(NAME luma_session_archive_tests COMMAND luma_session_archive_tests)

add_executable(luma_ai_service_health_tests tests/AiServiceHealthTests.cpp)
target_include_directories(luma_ai_service_health_tests PRIVATE include)
target_compile_features(luma_ai_service_health_tests PRIVATE cxx_std_20)
target_link_libraries(luma_ai_service_health_tests PRIVATE winhttp)
add_test(NAME luma_ai_service_health_tests COMMAND luma_ai_service_health_tests)
set_tests_properties(luma_ai_service_health_tests PROPERTIES TIMEOUT 15)

# Gateway code stays beside the actual executable, never in a user profile.
if(TARGET luma_studio)
  add_custom_target(luma_ai_gateway_files
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:luma_studio>/ai-service"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/../../../server/ai-gateway/python/gateway.py"
      "${CMAKE_CURRENT_SOURCE_DIR}/../../../server/ai-gateway/python/provider_settings.py"
      "$<TARGET_FILE_DIR:luma_studio>/ai-service"
    VERBATIM)
  add_dependencies(luma_studio luma_ai_gateway_files)
endif()
add_executable(luma_local_ai_service_tests tests/LocalAiServiceTests.cpp)
target_include_directories(luma_local_ai_service_tests PRIVATE include)
target_compile_features(luma_local_ai_service_tests PRIVATE cxx_std_20)
target_compile_options(luma_local_ai_service_tests PRIVATE /utf-8)
target_link_libraries(luma_local_ai_service_tests PRIVATE winhttp ws2_32)
add_test(NAME luma_local_ai_service_tests COMMAND luma_local_ai_service_tests)
set_tests_properties(luma_local_ai_service_tests PROPERTIES TIMEOUT 35)

add_executable(luma_session_archive_search_tests tests/SessionArchiveSearchTests.cpp)
target_include_directories(luma_session_archive_search_tests PRIVATE include)
target_compile_features(luma_session_archive_search_tests PRIVATE cxx_std_20)
target_compile_options(luma_session_archive_search_tests PRIVATE /utf-8)
target_link_libraries(luma_session_archive_search_tests PRIVATE ole32)
add_test(NAME luma_session_archive_search_tests COMMAND luma_session_archive_search_tests)
set_tests_properties(luma_session_archive_search_tests PROPERTIES TIMEOUT 20)

add_executable(luma_account_ui_fixture tests/AccountUiFixture.cpp)
target_link_libraries(luma_account_ui_fixture PRIVATE luma_auth)

add_executable(luma_account_connection_settings_tests tests/AccountConnectionSettingsTests.cpp)
target_include_directories(luma_account_connection_settings_tests PRIVATE include)
target_compile_features(luma_account_connection_settings_tests PRIVATE cxx_std_20)
target_compile_options(luma_account_connection_settings_tests PRIVATE /utf-8 /UNDEBUG)
target_link_libraries(luma_account_connection_settings_tests PRIVATE ole32)
add_test(NAME luma_account_connection_settings_tests COMMAND luma_account_connection_settings_tests)
add_executable(luma_account_entrance_layout_tests tests/AccountEntranceLayoutTests.cpp)
target_link_libraries(luma_account_entrance_layout_tests PRIVATE luma_studio_preview)
target_compile_options(luma_account_entrance_layout_tests PRIVATE /utf-8 /UNDEBUG)
add_test(NAME luma_account_entrance_layout_tests COMMAND luma_account_entrance_layout_tests)

# One MSBuild dependency graph instead of reloading shared projects for each EXE.
if(LUMA_PREVIEW_STANDALONE)
  add_custom_target(luma_client_verification DEPENDS
    luma_account_entrance_layout_tests luma_account_connection_settings_tests
    luma_auth_integration_tests luma_client_account_tests luma_account_ui_fixture
    luma_auth_server luma_email_provider_tests luma_sms_provider_tests
    luma_studio luma_signaling_server luma_meeting_ui_fixture luma_meeting_render_tests
    luma_session_ai_tests luma_session_ai_gateway_tests luma_caption_overlay_tests
    luma_ui_locale_tests luma_ui_accessibility_tests luma_transcript_view_tests luma_transcript_panel_tests
    luma_ai_provider_settings_tests luma_session_export_folders_tests luma_session_archive_tests luma_session_archive_search_tests
    luma_ai_service_health_tests luma_local_ai_service_tests)
endif()

# Parse copied invitations without joining a meeting or changing identity.
add_executable(luma_meeting_invitation_tests tests/MeetingInvitationTests.cpp)
target_include_directories(luma_meeting_invitation_tests PRIVATE include)
target_compile_features(luma_meeting_invitation_tests PRIVATE cxx_std_20)
target_compile_options(luma_meeting_invitation_tests PRIVATE /utf-8)
add_test(NAME luma_meeting_invitation_tests COMMAND luma_meeting_invitation_tests)
set_tests_properties(luma_meeting_invitation_tests PROPERTIES TIMEOUT 10)

# User-owned encrypted STUN/TURN defaults shared by new calls and meetings.
add_executable(luma_preview_network_settings_tests tests/PreviewNetworkSettingsTests.cpp)
target_include_directories(luma_preview_network_settings_tests PRIVATE include)
target_compile_features(luma_preview_network_settings_tests PRIVATE cxx_std_20)
target_compile_options(luma_preview_network_settings_tests PRIVATE /utf-8)
target_link_libraries(luma_preview_network_settings_tests PRIVATE crypt32 ole32 ws2_32)
add_test(NAME luma_preview_network_settings_tests COMMAND luma_preview_network_settings_tests)
set_tests_properties(luma_preview_network_settings_tests PROPERTIES TIMEOUT 20)
if(TARGET luma_client_verification)
  add_dependencies(luma_client_verification
    luma_preview_network_settings_tests luma_meeting_invitation_tests
    luma_user_lookup_tests luma_friend_request_store_tests luma_friend_reply_tests luma_contact_call_tests)
endif()
