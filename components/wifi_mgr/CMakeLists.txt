# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "wifi_mgr.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_wifi esp_netif esp_event esp_timer settings)

 
 
