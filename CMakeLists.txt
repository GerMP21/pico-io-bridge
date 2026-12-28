cmake_minimum_required(VERSION 3.13)

#set(TINYUSB_DEBUG_LEVEL 2)

include(pico-sdk/pico_sdk_init.cmake)

project(dln2_project)

pico_sdk_init()

# dln2-rs485 is the same, but it controls the direction of RS-485 transceivers
foreach(name dln2 dln2-rs485)
    add_executable(${name}
        main.c
        usb_descriptors.c
        driver.c
        usb-guard.c
        dln2.c
        dln2-pin.c
        dln2-gpio.c
        dln2-onewire.c
        onewire.c
        dln2-pwm.c
        pwm-out.c
        dln2-i2c.c
        i2c-bus.c
        dln2-spi.c
        dln2-adc.c
        adc-stream.c
        cdc-uart.c
        pio-uart.c
        logic/capture.c
        logic/sump.c
        logic/trigger.c
        i2c-at24.c
        i2c-at24-flash.c
    )

    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_LIST_DIR})

    # enable=1 to get debug output on uart0
    pico_enable_stdio_uart(${name} 0)

    target_link_libraries(${name} PRIVATE
        pico_stdlib
        pico_unique_id
        tinyusb_board
        tinyusb_device
        hardware_adc
        hardware_dma
        hardware_exception
        hardware_gpio
        hardware_i2c
        hardware_pio
        hardware_pwm
        hardware_spi
    )

    # For usb-guard.c
    target_link_options(${name} PRIVATE "LINKER:--wrap=dcd_edpt_xfer")

    pico_add_extra_outputs(${name})
endforeach()

target_compile_definitions(dln2-rs485 PRIVATE CDC_UART_RS485=1)
