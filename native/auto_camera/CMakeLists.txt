add_library(map_auto_camera STATIC terrain.cpp camera.cpp worker.cpp)
target_link_libraries(map_auto_camera PUBLIC map_assets)

add_executable(map_auto_camera_tests tests.cpp replay.cpp)
target_link_libraries(map_auto_camera_tests PRIVATE map_auto_camera)
add_test(NAME native_auto_camera COMMAND map_auto_camera_tests)
