// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#pragma once

#define MQTT_PARAM_COUNT 8

static const char s_sensor[]    = "sensor";
static const char s_number[]    = "number";
// class
static const char c_total[]         = "total";
static const char c_measurement[]   = "measurement";
// device
static const char d_water[]     = "water";
static const char d_flow[]      = "volume_flow_rate";
static const char d_rssi[]      = "signal_strength";
static const char d_duration[]  = "duration";
// names & units
static const char n_total[]     = "Total";
static const char u_m3[]        = "m³";
static const char n_flow[]      = "Flow";
static const char u_flow[]      = "L/min";
static const char n_set_total[] = "Set total";
static const char n_lpp[]       = "Liters per pulse";
static const char u_l[]         = "L";
static const char n_debounce[]  = "Reed debounce";
static const char n_rearm[]     = "Reed rearm";
static const char u_ms[]        = "ms";
static const char n_diag_per[]  = "MQTT diag period";
static const char n_stat_per[]  = "Stat send period";
static const char u_sec[]       = "s";
static const char n_rssi[]      = "RSSI";
static const char u_rssi[]      = "dBm";
// ids
static const char i_water[]     = "water";          /* основной сенсор; атрибуты: liters, liters_per_pulse */
static const char i_flow[]      = "flow";
static const char i_set_total[] = "set_total";
static const char i_lpp[]       = "liters_per_pulse";
static const char i_debounce[]  = "debounce";
static const char i_rearm[]     = "rearm";
static const char i_diag_per[]  = "diag_period";
static const char i_stat_per[]  = "stat_period";
static const char i_rssi[]      = "rssi";
static const char i_mac[]       = "mac";
static const char i_chip[]      = "chip_id";
static const char i_ip[]        = "ip";
// category
static const char cat_diag[] = "diagnostic";
static const char cat_conf[] = "config";
// icons
static const char icon_water[]      = "mdi:water-pump";
static const char icon_flow[]       = "mdi:water-sync";
static const char icon_counter[]    = "mdi:counter";
static const char icon_period[]     = "mdi:timer-cog-outline";
static const char icon_reed[]       = "mdi:magnet";
static const char icon_rssi[]       = "mdi:wifi";

/* Ключ числа литров в атрибутах основного сенсора: по нему состояние восстанавливается после перезагрузки */
#define LITERS_KEY "liters"

static const char *const GENERAL_ENTITIES[][MQTT_PARAM_COUNT] = {
    // type,    name,        sensor_id,   state_class,    dev_class,   unit,     cat,       icon
    {s_sensor,  n_total,     i_water,     c_total,        d_water,     u_m3,     "",        icon_water},
    {s_sensor,  n_flow,      i_flow,      c_measurement,  d_flow,      u_flow,   "",        icon_flow},
    {s_number,  n_set_total, i_set_total, "",             "",          u_l,      cat_conf,  icon_counter},
    {s_number,  n_lpp,       i_lpp,       "",             "",          u_l,      cat_conf,  icon_counter},
    {s_number,  n_debounce,  i_debounce,  "",             d_duration,  u_ms,     cat_conf,  icon_reed},
    {s_number,  n_rearm,     i_rearm,     "",             d_duration,  u_ms,     cat_conf,  icon_reed},
    {s_number,  n_diag_per,  i_diag_per,  "",             d_duration,  u_sec,    cat_conf,  icon_period},
    {s_number,  n_stat_per,  i_stat_per,  "",             d_duration,  u_sec,    cat_conf,  icon_period},
    {s_sensor,  n_rssi,      i_rssi,      c_measurement,  d_rssi,      u_rssi,   cat_diag,  icon_rssi},
};

#define GENERAL_ENTITY_COUNT (sizeof(GENERAL_ENTITIES) / sizeof(GENERAL_ENTITIES[0]))

/* Границы number-сущностей (без min/max HA использует 1..100). Ключ - sensor_id. */
typedef struct {
    const char *id;
    float min, max, step;
} number_limits_t;

static const number_limits_t NUMBER_LIMITS[] = {
    {"set_total",        0, 4000000000.0f, 1},  /* литры, целое число: HA не даёт вводить дробные значения при шаге < 1 */
    {"liters_per_pulse", 1, 1000, 1},
    {"debounce",         5, 1000, 1},
    {"rearm",            10, 5000, 1},
    {"diag_period",      60, 3600, 1},
    {"stat_period",      60, 86400, 1},
};
