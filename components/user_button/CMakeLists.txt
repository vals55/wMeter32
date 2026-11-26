# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "user_button.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_gpio freertos esp_timer)

 
 
