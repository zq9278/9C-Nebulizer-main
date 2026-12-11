# Pinned upstream dependencies

Sources required for an offline ARM GCC bare-metal build are vendored here. Upstream files are
unmodified; project configuration lives in `include/`.

| Directory | Upstream | Version |
|---|---|---|
| CMSIS | https://github.com/ARM-software/CMSIS_5 | 5.9.0 |
| STM32G0 | https://github.com/STMicroelectronics/cmsis-device-g0 | v1.4.4 |
| STM32G0_HAL | https://github.com/STMicroelectronics/stm32g0xx-hal-driver | v1.4.6 |

Each directory includes the upstream license. `python tools/vendor_dependencies.py`
restores selected files from these tags, if needed. The normal build uses local files.
