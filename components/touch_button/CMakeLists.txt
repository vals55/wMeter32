# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "touch_button.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_touch_sens esp_driver_gpio board_config freertos esp_timer log)
