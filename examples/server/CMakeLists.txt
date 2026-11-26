# transcribe-server: OpenAI-compatible HTTP server example.
#
# Deliberately dependency-free: HTTP/1.1 parsing, multipart/form-data, and the
# OpenAI response shapes are hand-rolled (http.cpp / multipart.cpp /
# openai.cpp / net.cpp). Those four translation units form a static library so
# the unit tests can link the logic without pulling in the socket accept loop.

add_library(transcribe-server-lib STATIC
    http.cpp
    multipart.cpp
    net.cpp
    openai.cpp
)

target_include_directories(transcribe-server-lib
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        # openai.cpp (and its unit test) reads the transcribe_status enum to
        # map a failed run onto an HTTP status. Header-only use: the archive
        # still links against nothing.
        ${CMAKE_SOURCE_DIR}/include
)

transcribe_apply_warnings(transcribe-server-lib)

# The socket shim is the only platform-specific piece (POSIX vs Winsock).
if(WIN32)
    target_link_libraries(transcribe-server-lib PUBLIC ws2_32)
endif()

add_executable(transcribe-server
    main.cpp
)

target_link_libraries(transcribe-server
    PRIVATE
        transcribe-server-lib
        transcribe
        transcribe-common-example
)

transcribe_apply_warnings(transcribe-server)
