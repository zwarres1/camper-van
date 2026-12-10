target_sources(app PRIVATE
    network_thread.cpp
)

target_sources_ifdef(CONFIG_VAN_TEST_SHELL app PRIVATE
    van_test_shell.cpp
)

target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
