add_library(arm11_testlib INTERFACE)
target_include_directories(arm11_testlib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(arm11_testlib INTERFACE arm11)

foreach(t sha256 lzback container decode_arm decode_thumb analysis)
  add_executable(test_${t} test_${t}.cpp)
  target_link_libraries(test_${t} PRIVATE arm11_testlib)
  add_test(NAME arm11_${t} COMMAND test_${t})
endforeach()

# CLI end to end on a synthetic image written by the test itself.
add_executable(test_cli_image test_cli_image.cpp)
target_link_libraries(test_cli_image PRIVATE arm11_testlib)
add_test(NAME arm11_cli COMMAND test_cli_image $<TARGET_FILE:arm11-analyze> ${CMAKE_CURRENT_BINARY_DIR}/cli_image.3ds)
