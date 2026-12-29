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
