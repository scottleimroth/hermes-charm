# Source me:  . tools/idf-env.sh
# Uses the ESP-IDF v5.5.5 + toolchain that PlatformIO (pioarduino) already downloaded on the box.
# (PlatformIO's own scons build mangles esp_lvgl_adapter's "-include" flag, so we drive idf.py directly.)
PIO=${PIO_HOME:-/home/box/.platformio}
export IDF_PATH=$PIO/packages/framework-espidf
export IDF_PYTHON_ENV_PATH=$PIO/idf5.5.5-charm-venv
export ESP_ROM_ELF_DIR=$PIO/packages/tool-esp-rom-elfs/
export PATH=$IDF_PYTHON_ENV_PATH/bin:$PIO/packages/toolchain-xtensa-esp-elf/bin:$PIO/packages/tool-cmake/bin:$PIO/packages/tool-ninja:$IDF_PATH/tools:$PATH
export IDF_COMPONENT_MANAGER=1
alias idf.py="python $IDF_PATH/tools/idf.py"
export IDF_PYTHON_CHECK_CONSTRAINTS=no
