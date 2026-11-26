# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "stats_push.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_http_client esp-tls esp_timer settings wifi_mgr water_counter ntp_sync)
