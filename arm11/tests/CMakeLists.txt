add_library(arm11_testlib INTERFACE)
target_include_directories(arm11_testlib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(arm11_testlib INTERFACE arm11)

foreach(t sha256 lzback container decode_arm decode_thumb analysis)
  add_executable(test_${t} test_${t}.cpp)
  target_link_libraries(test_${t} PRIVATE arm11_testlib)
  add_test(NAME arm11_${t} COMMAND test_${t})
endforeach()

# The service HLE (ctrhle) against a fake environment: synthetic IPC command buffers, no runtime and no game.
add_executable(test_hle test_hle.cpp)
target_link_libraries(test_hle PRIVATE arm11_testlib ctrhle)
target_include_directories(test_hle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../hle/src)
add_test(NAME arm11_hle COMMAND test_hle)
foreach(t dsp aac y2r pica_shader pica_glsl pica_gpu pica_scenes pica_lighting)
  add_executable(test_${t} test_${t}.cpp)
  target_link_libraries(test_${t} PRIVATE arm11_testlib ctrhle)
  target_include_directories(test_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../hle/src)
  add_test(NAME arm11_${t} COMMAND test_${t})
endforeach()

# The host GPU backend against the software model, on a real or offscreen OpenGL 3.3 core context (skipped, exit code 77, when none can be made).
if(TARGET SDL3::SDL3)
  add_executable(test_pica_gl test_pica_gl.cpp)
  target_link_libraries(test_pica_gl PRIVATE arm11_testlib ctrhle SDL3::SDL3)
  target_include_directories(test_pica_gl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../hle/src)
  add_test(NAME arm11_pica_gl COMMAND test_pica_gl)
  set_tests_properties(arm11_pica_gl PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen" SKIP_RETURN_CODE 77)
  add_executable(test_window_gl test_window_gl.cpp)
  target_link_libraries(test_window_gl PRIVATE arm11_testlib ctrhle arm11host SDL3::SDL3)
  target_include_directories(test_window_gl PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../hle/src ${CMAKE_CURRENT_SOURCE_DIR}/../host/include)
  add_test(NAME arm11_window_gl COMMAND test_window_gl)
  set_tests_properties(arm11_window_gl PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen;SDL_AUDIODRIVER=dummy" SKIP_RETURN_CODE 77)
endif()

# Rasterizer benchmark (not a test, not built by default): cmake --build . --target bench_pica
add_executable(bench_pica EXCLUDE_FROM_ALL bench_pica.cpp)
target_link_libraries(bench_pica PRIVATE ctrhle)

# The invalid-VFP-operation debugging hook of the runtime.
add_executable(test_invalid_op test_invalid_op.cpp)
target_link_libraries(test_invalid_op PRIVATE arm11_testlib arm11rt)
target_include_directories(test_invalid_op PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include)
add_test(NAME arm11_invalid_op COMMAND test_invalid_op)

# CLI end to end on a synthetic image written by the test itself.
add_executable(test_cli_image test_cli_image.cpp)
target_link_libraries(test_cli_image PRIVATE arm11_testlib)
add_test(NAME arm11_cli COMMAND test_cli_image $<TARGET_FILE:arm11-analyze> ${CMAKE_CURRENT_BINARY_DIR}/cli_image.3ds)

# End to end: generate C++ from synthetic programs, compile it with the host compiler and run it. The compiler, the include
# directory, the runtime library and the runner come from here.
set(E2E_DEFS
  ARM11_TEST_CXX="${CMAKE_CXX_COMPILER}"
  ARM11_TEST_CMAKE="${CMAKE_COMMAND}"
  ARM11_TEST_CONFIG="$<CONFIG>"
  ARM11_TEST_GENERATOR="${CMAKE_GENERATOR}"
  ARM11_TEST_PLATFORM="${CMAKE_GENERATOR_PLATFORM}"
  ARM11_TEST_MAKE="${CMAKE_MAKE_PROGRAM}"
  ARM11_TEST_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/../include"
  ARM11_TEST_RUNNER="${CMAKE_CURRENT_SOURCE_DIR}/e2e_runner.cpp"
  ARM11_TEST_RT_LIB="$<TARGET_FILE:arm11rt>"
  ARM11_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}")
# The tests below build the generated code with a throwaway CMake project (e2e_util.hpp, build_exe) and talk to the result over its standard
# input and output: Linux and Windows (GCC, Clang, MSVC).
foreach(t e2e_flow e2e_cases)
  add_executable(test_${t} test_${t}.cpp)
  target_link_libraries(test_${t} PRIVATE arm11_testlib)
  target_compile_definitions(test_${t} PRIVATE ${E2E_DEFS})
  add_dependencies(test_${t} arm11rt)
  add_test(NAME arm11_${t} COMMAND test_${t})
endforeach()

# The front end model (scripted input, screen layout, controller state) and, with SDL3, the window with synthetic events on the dummy video driver.
add_executable(test_frontend test_frontend.cpp)
target_link_libraries(test_frontend PRIVATE arm11_testlib ctrhle arm11host)
target_include_directories(test_frontend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../host/include)
add_test(NAME arm11_frontend COMMAND test_frontend)
if(TARGET SDL3::SDL3)
  add_executable(test_window test_window.cpp)
  target_link_libraries(test_window PRIVATE arm11_testlib ctrhle arm11host SDL3::SDL3)
  target_include_directories(test_window PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../host/include)
  add_test(NAME arm11_window COMMAND test_window)
  set_tests_properties(arm11_window PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy")
  # The window on a real X server (Xvfb, Xephyr or a nested Xwayland started by the script) with real key and mouse events; skipped without one.
  if(UNIX AND NOT APPLE)
    add_executable(test_window_real test_window_real.cpp)
    target_link_libraries(test_window_real PRIVATE arm11_testlib ctrhle arm11host SDL3::SDL3)
    target_include_directories(test_window_real PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../host/include)
    add_test(NAME arm11_window_real COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/window_real.sh $<TARGET_FILE:test_window_real>)
    set_tests_properties(arm11_window_real PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 90)
    # A virtual controller made through /dev/uinput that SDL opens (skipped without access to it).
    add_test(NAME arm11_window_pad COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/window_pad.sh $<TARGET_FILE:test_window_real>)
    set_tests_properties(arm11_window_pad PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  endif()
endif()

# The audio outputs: the WAV writer and (SDL3) the audio stream on the dummy driver.
add_executable(test_audio test_audio.cpp)
target_link_libraries(test_audio PRIVATE arm11_testlib arm11host)
target_include_directories(test_audio PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../host/include)
add_test(NAME arm11_audio COMMAND test_audio)
if(TARGET SDL3::SDL3)
  target_compile_definitions(test_audio PRIVATE ARM11_HAVE_SDL=1)
  target_link_libraries(test_audio PRIVATE SDL3::SDL3)
  set_tests_properties(arm11_audio PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy")
endif()

# 3ds-run end to end: arm11-gen on a synthetic NCCH, the generated sources built with the host library (when the tests are built, so every
# system uses its own compiler and flags: warnings are errors, the generated code must compile clean), the resulting 3ds-run started on the image.
add_executable(host_image_maker test_host.cpp)  # test_host --image NAME FILE: the same program, only the images are made with it
target_link_libraries(host_image_maker PRIVATE arm11_testlib)
target_compile_definitions(host_image_maker PRIVATE ARM11_TEST_GEN="" ARM11_TEST_PROG="" ARM11_TEST_IMAGE="")
foreach(t basic threads syscore mutex_exit arbiter hle_srv hle_gsp hle_errf unimplemented_svc spin bad_call timer thread_gone wake_order)
  set(HD ${CMAKE_CURRENT_BINARY_DIR}/host_${t})
  add_executable(test_host_${t} test_host.cpp)
  target_link_libraries(test_host_${t} PRIVATE arm11_testlib)
  add_custom_command(OUTPUT ${HD}/prog.cxi
    COMMAND ${CMAKE_COMMAND} -E make_directory ${HD}
    COMMAND host_image_maker --image ${t} ${HD}/prog.cxi
    DEPENDS host_image_maker)
  add_custom_command(OUTPUT ${HD}/gen/main.cpp ${HD}/gen/arm11_decls.hpp ${HD}/gen/arm11_gen_0000.cpp ${HD}/gen/arm11_program.cpp
    COMMAND arm11-gen ${HD}/prog.cxi ${HD}/gen
    DEPENDS arm11-gen ${HD}/prog.cxi)
  add_executable(host_prog_${t} ${HD}/gen/main.cpp ${HD}/gen/arm11_gen_0000.cpp ${HD}/gen/arm11_program.cpp)
  target_include_directories(host_prog_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../include ${CMAKE_CURRENT_SOURCE_DIR}/../host/include ${HD}/gen)
  target_link_libraries(host_prog_${t} PRIVATE arm11host arm11rt arm11)
  if(MSVC)
    target_compile_options(host_prog_${t} PRIVATE /W3 /WX /utf-8 /bigobj /fp:precise /Od)
    target_compile_definitions(host_prog_${t} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  else()
    target_compile_options(host_prog_${t} PRIVATE -O0 -Wall -Wextra -Werror -ffp-contract=off)
  endif()
  arm11_utf8_manifest(host_prog_${t})
  target_compile_definitions(test_host_${t} PRIVATE ${E2E_DEFS}
    ARM11_TEST_GEN="$<TARGET_FILE:arm11-gen>"
    ARM11_TEST_PROG="$<TARGET_FILE:host_prog_${t}>"
    ARM11_TEST_IMAGE="${HD}/prog.cxi")
  add_dependencies(test_host_${t} arm11-gen host_prog_${t})
  add_test(NAME arm11_host_${t} COMMAND test_host_${t} ${t})
  set_tests_properties(arm11_host_${t} PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=offscreen;SDL_AUDIODRIVER=dummy")
endforeach()

# arm11-gen command line, and the CMake project it writes
add_executable(test_gen_cli test_gen_cli.cpp)
target_link_libraries(test_gen_cli PRIVATE arm11_testlib)
target_compile_definitions(test_gen_cli PRIVATE ${E2E_DEFS})
add_dependencies(test_gen_cli arm11-gen arm11host)
add_test(NAME arm11_gen_cli COMMAND test_gen_cli $<TARGET_FILE:arm11-gen> ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_COMMAND} x)
