cmake_minimum_required(VERSION 3.20)

add_executable(publisher_tests
    unit/test_config_loader.cpp
    unit/test_state_machine.cpp
    unit/test_metrics_store.cpp
    unit/test_atomic_file.cpp
    unit/test_backoff.cpp
    unit/test_placeholder_renderer.cpp
    unit/test_log_sink.cpp
    unit/test_frame_pump.cpp
    unit/test_gpu_texture_snapshot.cpp
    unit/test_supervisor_logic.cpp
    unit/test_url_redact.cpp
    unit/test_rtsp_publisher_client.cpp
)

target_link_libraries(publisher_tests PRIVATE publisher_lib)

target_include_directories(publisher_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)

# The RTSP client test loads the FFmpeg DLLs, which are not on PATH when FFmpeg
# comes from deps/ffmpeg instead of MSYS2.
if(FFMPEG_ROOT)
    file(GLOB FFMPEG_DLLS "${FFMPEG_ROOT}/bin/*.dll")
    if(FFMPEG_DLLS)
        add_custom_command(TARGET publisher_tests POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${FFMPEG_DLLS} $<TARGET_FILE_DIR:publisher_tests>)
    endif()
endif()

enable_testing()
add_test(NAME publisher_tests COMMAND publisher_tests)
