cmake_minimum_required(VERSION 3.13)
project(zipbridge_tests C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
enable_testing()

set(SRC_DIR ${CMAKE_CURRENT_LIST_DIR}/../src)

# Firmware sources under test and test programs. Each task adds to these lists.
set(FW_SRC board.c bus.c leds.c console.c exercise.c scan.c ppa_port.c ppa.c imm_probe.c disk.c zip.c features.c mode_page.c rescue.c)
set(TESTS fake bus leds console exercise scan ppa_port ppa imm_probe disk zip features rescue)

add_compile_options(-Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer)
add_link_options(-fsanitize=address,undefined)

list(TRANSFORM FW_SRC PREPEND ${SRC_DIR}/)
add_library(fw_core STATIC ${FW_SRC} fake_board.c fake_io.c fake_zip.c)
target_include_directories(fw_core PUBLIC ${SRC_DIR} ${CMAKE_CURRENT_LIST_DIR})

foreach(t ${TESTS})
    add_executable(test_${t} test_${t}.c)
    target_link_libraries(test_${t} fw_core)
    if(NOT t STREQUAL ppa AND NOT t STREQUAL rescue)
        add_test(NAME ${t} COMMAND test_${t})
    endif()
endforeach()
# Slow (simulated 1 s timeouts): run in parts, so ctest -j helps.
foreach(i RANGE 5)
    add_test(NAME ppa_${i} COMMAND test_ppa ${i} 6)
    add_test(NAME rescue_${i} COMMAND test_rescue ${i} 6)
endforeach()

# The real firmware code behind a pseudo-terminal, for the tests of the Mac programs.
add_executable(sim_board sim_board.c)
target_link_libraries(sim_board fw_core)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    # One entry per test, so that ctest -j runs them side by side.
    foreach(tool zipimage zipscope_app)
        set(tests ${CMAKE_CURRENT_LIST_DIR}/../../tools/test_${tool}.py)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${tests})
        file(STRINGS ${tests} lines REGEX "^    def test_")
        foreach(line ${lines})
            string(REGEX REPLACE "^    def (test_[a-z0-9_]+).*" "\\1" name "${line}")
            add_test(NAME ${tool}_${name} COMMAND ${Python3_EXECUTABLE} ${tests} -k ${name})
            set_tests_properties(${tool}_${name} PROPERTIES TIMEOUT 60 ENVIRONMENT "SIM_BOARD=$<TARGET_FILE:sim_board>")
        endforeach()
    endforeach()
endif()

# The parts of tools/zipscope.html that don't touch the page, if Node is installed.
find_program(NODE node)
if(NODE)
    foreach(t zipscope zipscope_files)
        add_test(NAME ${t} COMMAND ${NODE} --test ${CMAKE_CURRENT_LIST_DIR}/../../tools/test_${t}.js)
    endforeach()
endif()
