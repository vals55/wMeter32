# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "ha_discovery.c"
                       INCLUDE_DIRS "include"
                       REQUIRES mqtt_mgr settings water_counter wifi_mgr ntp_sync ota_update esp_timer esp_hw_support freertos)
