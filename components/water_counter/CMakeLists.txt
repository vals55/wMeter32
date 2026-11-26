# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "reed_fsm.c" "water_counter.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_gpio esp_timer freertos)
