cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD waveshare_rp2350_geek)
if(NOT DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_PATH /usr/share/pico-sdk)
endif()

include(pico_sdk_import.cmake)

project(purrkey C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

add_executable(purrkey cat.c anim.c prompt.c draw.c theme.c render.c link.c tune.c bootsel.c lcd.c usb.c hid.c cbor.c ctap.c u2f.c mgmt.c crypto.c store.c)
target_include_directories(purrkey PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(purrkey pico_multicore pico_mbedtls tinyusb_device pico_usb_reset pico_unique_id pico_stdlib pico_rand pico_flash hardware_flash hardware_pio hardware_dma hardware_pwm)
pico_generate_pio_header(purrkey ${CMAKE_CURRENT_LIST_DIR}/lcd.pio)
pico_enable_stdio_usb(purrkey 1)
pico_enable_stdio_uart(purrkey 0)
pico_set_binary_type(purrkey copy_to_ram)
pico_add_extra_outputs(purrkey)
target_compile_definitions(purrkey PRIVATE SYS_CLK_HZ=225000000 PLL_SYS_VCO_FREQ_HZ=1350000000 PLL_SYS_POSTDIV1=6 PLL_SYS_POSTDIV2=1)
pico_clone_default_boot_stage2(purrkey_bs2)
target_compile_definitions(purrkey_bs2 PRIVATE PICO_FLASH_SPI_CLKDIV=3)
pico_set_boot_stage2(purrkey purrkey_bs2)
# 1209:000a is a pid.codes test pid, not unique, private testing only
target_compile_definitions(purrkey PRIVATE USBD_VID=0x1209 USBD_PID=0x000a USBD_MANUFACTURER="codelif" USBD_PRODUCT="purrkey")
target_compile_definitions(purrkey PRIVATE PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1 PICO_ENABLE_USB_RESET_VIA_BAUD_RATE=1 PICO_USB_RESET_SUPPORT_MS_OS_20_DESCRIPTOR=0 PICO_STDIO_USB_ENABLE_TINYUSB_INIT=1 PICO_STDIO_USB_ENABLE_IRQ_BACKGROUND_TASK=1)
