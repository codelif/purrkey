cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD waveshare_rp2350_geek)
if(NOT DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH /usr/share/pico-sdk)
endif()

include(pico_sdk_import.cmake)

project(circle C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

add_executable(circle main.c ball.c bricks.c pong.c lcd.c)
target_link_libraries(circle pico_stdlib pico_rand hardware_pio hardware_dma hardware_pwm)
pico_generate_pio_header(circle ${CMAKE_CURRENT_LIST_DIR}/lcd.pio)

pico_enable_stdio_usb(circle 1)
pico_enable_stdio_uart(circle 0)
pico_add_extra_outputs(circle)

add_executable(rowtest rowtest.c lcd.c)
target_link_libraries(rowtest pico_stdlib hardware_pio hardware_dma hardware_pwm)
pico_generate_pio_header(rowtest ${CMAKE_CURRENT_LIST_DIR}/lcd.pio)
pico_enable_stdio_usb(rowtest 1)
pico_enable_stdio_uart(rowtest 0)
pico_add_extra_outputs(rowtest)

add_executable(cat cat.c lcd.c)
target_link_libraries(cat pico_stdlib pico_rand hardware_pio hardware_dma hardware_pwm)
pico_generate_pio_header(cat ${CMAKE_CURRENT_LIST_DIR}/lcd.pio)
pico_enable_stdio_usb(cat 1)
pico_enable_stdio_uart(cat 0)
pico_add_extra_outputs(cat)
