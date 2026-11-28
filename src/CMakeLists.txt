# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "main.c" REQUIRES settings wifi_mgr captive_portal user_button touch_button board_config display_ui water_counter status_led stats_push mqtt_mgr ha_discovery ota_update ntp_sync esp_timer)
