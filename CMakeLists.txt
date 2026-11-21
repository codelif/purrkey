cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD waveshare_rp2350_geek)
if(NOT DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH /usr/share/pico-sdk)
endif()

include(pico_sdk_import.cmake)

project(circle C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

add_executable(circle main.c bootsel.c ball.c bricks.c pong.c lcd.c)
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

add_executable(cat cat.c anim.c draw.c theme.c render.c link.c tune.c bootsel.c lcd.c)
target_link_libraries(cat pico_stdlib pico_rand pico_flash hardware_flash hardware_pio hardware_dma hardware_pwm)
pico_generate_pio_header(cat ${CMAKE_CURRENT_LIST_DIR}/lcd.pio)
pico_enable_stdio_usb(cat 1)
pico_enable_stdio_uart(cat 0)
pico_add_extra_outputs(cat)
target_compile_definitions(cat PRIVATE SYS_CLK_HZ=225000000 PLL_SYS_VCO_FREQ_HZ=1350000000 PLL_SYS_POSTDIV1=6 PLL_SYS_POSTDIV2=1)
pico_clone_default_boot_stage2(cat_bs2)
target_compile_definitions(cat_bs2 PRIVATE PICO_FLASH_SPI_CLKDIV=3)
pico_set_boot_stage2(cat cat_bs2)
