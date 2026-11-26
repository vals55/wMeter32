# Copyright 2026 vals. All rights reserved.
# SPDX-License-Identifier: MIT
idf_component_register(SRCS "ntp_sync.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_netif lwip esp_event settings)

 
 
