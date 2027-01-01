set(common "../../../common")
if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
  set(usb_console esp_usb_cdc_rom_console)  # the console port of the ESP32-S2, ESP-IDF 5 has no such component
endif()
idf_component_register(
  SRCS "main.cpp" "${common}/Opt4001Console.cpp" "${common}/testkit/testkit_console.cpp"
  PRIV_INCLUDE_DIRS "." "${common}"
  REQUIRES OPT4001 esp_driver_i2c esp_driver_gpio esp_timer freertos
    esp_driver_uart esp_driver_usb_serial_jtag vfs ${usb_console}
)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra)

include("${common}/testkit/testkit_git.cmake")
testkit_git(${COMPONENT_LIB} OPT4001)
