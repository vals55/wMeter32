# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "display_ui.c"
                       INCLUDE_DIRS "include"
                       REQUIRES lcd wifi_mgr mqtt_mgr water_counter ntp_sync settings board_config esp_timer freertos log)
