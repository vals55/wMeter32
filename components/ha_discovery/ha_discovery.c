// Copyright 2026 vals. All rights reserved.
// SPDX-License-Identifier: MIT
#include "ha_discovery.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "mqtt_mgr.h"
#include "settings.h"
#include "water_counter.h"
#include "wifi_mgr.h"
#include "ntp_sync.h"
#include "resources.h"
#include "ota_update.h"

static const char *TAG = "ha";

/* Иерархия топиков: <mqtt_topic>/<номер чипа>/<id>/{state|set|attributes}, статус - <base>/status.
   Основа учёта - литры. Основной сенсор "Total" (м3, отображение) публикуется в <base>/water/state, а его
   атрибуты (JSON, retained) в <base>/water/attributes: {"liters":N,"liters_per_pulse":W}.
   Число литров из атрибутов используется для восстановления счётчика после перезагрузки (как в eMeter32).

   Что и когда уходит в MQTT:
   - по импульсу (изменению литров): только water/state и water/attributes; публикуется лишь если литры
     отличаются от уже опубликованных;
   - расход (flow): только когда его значение (с точностью 0.001 л/мин) изменилось;
   - диагностика (RSSI с атрибутами и текущие значения number-настроек): при подключении к брокеру,
     после команды из HA и раз в diag_period_s (по умолчанию 300 с).
   "Set total" - только команда из HA (м3 с точностью 0.001 = 1 литр): состояние не публикуется, сущность optimistic. */

static bool s_pub_have;             /* литры уже опубликованы после (пере)подключения */
static uint32_t s_pub_liters;
static bool s_flow_have;
static int32_t s_pub_flow_x1000;

/* ---------- JSON-строитель ---------- */

typedef struct { char *buf; size_t cap, len; } sb_t;

static void sb_add(sb_t *s, const char *fmt, ...) {
    if (s->len >= s->cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s->buf + s->len, s->cap - s->len, fmt, ap);
    va_end(ap);
    if (n > 0) s->len += (size_t)n;
}

static void sb_esc(sb_t *s, const char *v) {
    for (; *v; v++) {
        unsigned char ch = (unsigned char)*v;
        if (ch == '"' || ch == '\\') sb_add(s, "\\%c", ch);
        else if (ch < 0x20) sb_add(s, "\\u%04x", ch);
        else sb_add(s, "%c", ch);
    }
}

/* "key":"value", - пропускается, если значение пустое */
static void sb_kv(sb_t *s, const char *key, const char *val) {
    if (!val || !val[0]) return;
    sb_add(s, "\"%s\":\"", key);
    sb_esc(s, val);
    sb_add(s, "\",");
}

/* убирает последнюю запятую, если она есть */
static void sb_trim_comma(sb_t *s) {
    if (s->len > 0 && s->len < s->cap && s->buf[s->len - 1] == ',') s->buf[--s->len] = '\0';
}

/* ---------- Вспомогательное ---------- */

static bool is_number(const char *const *e) {
    return strcmp(e[0], s_number) == 0;
}

/* "Set total": только команда, без состояния */
static bool is_set_total(const char *id) {
    return !strcmp(id, i_set_total);
}

static void pub_state(const char *id, const char *val, bool retain) {
    char t[256];
    snprintf(t, sizeof(t), "%s/%s/state", mqtt_mgr_base_topic(), id);
    mqtt_mgr_publish(t, val, 0, retain);
}

/* литры -> "123.456" (м3) без плавающей точки: точное значение */
static void fmt_m3(uint32_t liters, char *out, size_t n) {
    snprintf(out, n, "%lu.%03lu", (unsigned long)(liters / 1000u), (unsigned long)(liters % 1000u));
}

/* ---------- Значения ---------- */

/* Значения диагностики и настроек (не литры и не расход) */
static bool get_general(const char *id, char *out, size_t n) {
    const settings_t *c = settings_get();
    if (!strcmp(id, i_lpp)) {
        snprintf(out, n, "%lu", (unsigned long)c->liters_per_pulse);
        return true;
    }
    if (!strcmp(id, i_debounce)) {
        snprintf(out, n, "%u", (unsigned)c->debounce_ms);
        return true;
    }
    if (!strcmp(id, i_rearm)) {
        snprintf(out, n, "%u", (unsigned)c->rearm_ms);
        return true;
    }
    if (!strcmp(id, i_diag_per)) {
        snprintf(out, n, "%u", (unsigned)c->diag_period_s);
        return true;
    }
    if (!strcmp(id, i_stat_per)) {
        snprintf(out, n, "%lu", (unsigned long)c->stats_period_s);
        return true;
    }
    if (!strcmp(id, i_rssi)) {
        int r = wifi_mgr_rssi();
        if (r == 0) {
            return false;
        }
        snprintf(out, n, "%d", r);
        return true;
    }
    return false;
}

/* Причина последнего сброса (esp_reset_reason): нужна, чтобы замечать незаметные перезагрузки */
static const char *reset_reason_str(void) {
    static char other[16];
    esp_reset_reason_t r = esp_reset_reason();
    switch (r) {
        case ESP_RST_POWERON:   return "poweron";
        case ESP_RST_EXT:       return "external";
        case ESP_RST_SW:        return "software";
        case ESP_RST_PANIC:     return "panic";
        case ESP_RST_INT_WDT:   return "int_wdt";
        case ESP_RST_TASK_WDT:  return "task_wdt";
        case ESP_RST_WDT:       return "wdt";
        case ESP_RST_DEEPSLEEP: return "deepsleep";
        case ESP_RST_BROWNOUT:  return "brownout";
        case ESP_RST_SDIO:      return "sdio";
        default:
            snprintf(other, sizeof(other), "other_%d", (int)r);
            return other;
    }
}

/* Минимальный остаток стека (байт за всё время работы) по задачам: stk_<имя>. Малое значение (< ~400) = стек пора увеличить.
   sys_evt/esp_timer/tiT - системные задачи (в sys_evt выполняются обработчики событий Wi-Fi, в esp_timer - опрос геркона). */
static const char *const STACK_TASKS[] = {
    "main", "sys_evt", "esp_timer", "tiT", "mqtt_task", "mqtt_wd", "wifi_roam", "water", "ha", "stats", "display", "touch", "button", "httpd",
};

static void sb_stacks(sb_t *s) {
    for (size_t i = 0; i < sizeof(STACK_TASKS) / sizeof(STACK_TASKS[0]); i++) {
        TaskHandle_t h = xTaskGetHandle(STACK_TASKS[i]);
        if (h) sb_add(s, "\"stk_%s\":%lu,", STACK_TASKS[i], (unsigned long)uxTaskGetStackHighWaterMark(h));
    }
}

/* Атрибуты сенсора RSSI: ip, mac, chip_id, reset_reason, uptime_s, heap_min, stk_* */
static void publish_rssi_attributes(void) {
    char buf[700], t[256], ip[20], m[20];
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(m, sizeof(m), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    sb_t s = { buf, sizeof(buf), 0 };
    sb_add(&s, "{");
    if (wifi_mgr_ip(ip, sizeof(ip)) == ESP_OK) sb_kv(&s, i_ip, ip);
    sb_kv(&s, i_mac, m);
    sb_kv(&s, i_chip, mqtt_mgr_chip_id());
    sb_kv(&s, "reset_reason", reset_reason_str());
    sb_add(&s, "\"uptime_s\":%lu,", (unsigned long)(esp_timer_get_time() / 1000000LL));
    sb_add(&s, "\"heap_min\":%lu,", (unsigned long)esp_get_minimum_free_heap_size());
    sb_stacks(&s);
    sb_trim_comma(&s);
    sb_add(&s, "}");
    if (s.len >= s.cap) return;
    snprintf(t, sizeof(t), "%s/%s/attributes", mqtt_mgr_base_topic(), i_rssi);
    mqtt_mgr_publish(t, buf, 0, true);
}

/* Литры: water/state и water/attributes. force = публиковать даже если литры не изменились */
static void publish_liters(bool force) {
    char v[40], buf[96], t[256];
    water_counter_data_t d;
    if (water_counter_get(&d) != ESP_OK || !d.restored || d.provisional) {
        return;     /* пока не восстановлено или значение предварительное - не публикуем, чтобы не затереть retained-значение */
    }
    if (!force && s_pub_have && d.total_l == s_pub_liters) {
        return;
    }
    fmt_m3(d.total_l, v, sizeof(v));
    pub_state(i_water, v, true);

    snprintf(buf, sizeof(buf), "{\"" LITERS_KEY "\":%lu,\"liters_per_pulse\":%lu}",
             (unsigned long)d.total_l, (unsigned long)water_counter_lpp());
    snprintf(t, sizeof(t), "%s/%s/attributes", mqtt_mgr_base_topic(), i_water);
    mqtt_mgr_publish(t, buf, 0, true);
    s_pub_liters = d.total_l;
    s_pub_have = true;
}

/* Расход: только при изменении значения (точность 0.001 л/мин) */
static void publish_flow(bool force) {
    char v[16];
    water_counter_data_t d;
    if (water_counter_get(&d) != ESP_OK) {
        return;
    }
    int32_t fx = (int32_t)lround(d.flow_lpm * 1000.0);
    if (!force && s_flow_have && fx == s_pub_flow_x1000) {
        return;
    }
    snprintf(v, sizeof(v), "%.3f", d.flow_lpm);
    pub_state(i_flow, v, false);
    s_pub_flow_x1000 = fx;
    s_flow_have = true;
}

/* Диагностика: RSSI (состояние и атрибуты) и текущие значения number-настроек */
static void publish_diag(void) {
    char v[48];
    for (size_t i = 0; i < GENERAL_ENTITY_COUNT; i++) {
        const char *const *e = GENERAL_ENTITIES[i];
        if (!strcmp(e[2], i_water) || !strcmp(e[2], i_flow) || is_set_total(e[2])) {
            continue;                                      /* литры и расход публикуются отдельно, "Set total" без состояния */
        }
        if (get_general(e[2], v, sizeof(v))) {
            pub_state(e[2], v, is_number(e));
        }
    }
    publish_rssi_attributes();
}

/* Всё сразу: при подключении к брокеру */
static void publish_all_states(void) {
    publish_diag();
    publish_liters(true);
    publish_flow(true);
}

/* ---------- Discovery ---------- */

static const number_limits_t *find_limits(const char *id) {
    for (size_t i = 0; i < sizeof(NUMBER_LIMITS) / sizeof(NUMBER_LIMITS[0]); i++) {
        if (!strcmp(NUMBER_LIMITS[i].id, id)) {
            return &NUMBER_LIMITS[i];
        }
    }
    return NULL;
}

/* блок "device" в конце JSON discovery */
static void add_device(sb_t *s) {
    const settings_t *c = settings_get();
    sb_add(s, "\"device\":{\"identifiers\":[\"");
    sb_esc(s, c->hostname);
    sb_add(s, "\"],");
    sb_kv(s, "name", c->hostname);
    sb_kv(s, "manufacturer", MANUFACTURER);
    char model[40];
    snprintf(model, sizeof(model), "%s", BRAND_NAME);
    sb_kv(s, "model", model);
    sb_kv(s, "sw_version", FIRMWARE_VERSION);
    char ip[20];
    if (wifi_mgr_ip(ip, sizeof(ip)) == ESP_OK) {
        char url[40];
        snprintf(url, sizeof(url), "http://%s", ip);
        sb_kv(s, "configuration_url", url);
    }
    sb_kv(s, "hw_version", HARDWARE_VERSION);
    sb_trim_comma(s);
    sb_add(s, "}}");
}

static void publish_discovery(const char *const *e) {
    const settings_t *c = settings_get();
    const char *type = e[0], *name = e[1], *id = e[2], *scls = e[3], *dcls = e[4];
    const char *unit = e[5], *cat = e[6], *icon = e[7];
    const char *base = mqtt_mgr_base_topic();

    char uid[96], topic[200], buf[1100], t[256];
    snprintf(uid, sizeof(uid), "%s_%s", c->hostname, id);
    snprintf(topic, sizeof(topic), "%s/%s/%s/%s/config", c->mqtt_discovery_topic, type, c->hostname, id);

    bool no_state = is_set_total(id);                   /* команда без состояния */
    sb_t s = { buf, sizeof(buf), 0 };
    sb_add(&s, "{");
    sb_kv(&s, "name", name);
    sb_kv(&s, "unique_id", uid);
    if (!no_state) {
        snprintf(t, sizeof(t), "%s/%s/state", base, id);
        sb_kv(&s, "state_topic", t);
    } else {
        sb_add(&s, "\"optimistic\":true,");             /* HA показывает последнее введённое значение */
    }
    snprintf(t, sizeof(t), "%s/status", base);
    sb_kv(&s, "availability_topic", t);
    if (!strcmp(id, i_water) || !strcmp(id, i_rssi)) {  /* атрибуты: liters/liters_per_pulse; ip, mac, chip_id... */
        snprintf(t, sizeof(t), "%s/%s/attributes", base, id);
        sb_kv(&s, "json_attributes_topic", t);
    }
    sb_kv(&s, "device_class", dcls);
    sb_kv(&s, "state_class", scls);
    sb_kv(&s, "unit_of_measurement", unit);
    sb_kv(&s, "entity_category", cat);
    sb_kv(&s, "icon", icon);
    if (!strcmp(id, i_water)) {
        sb_add(&s, "\"suggested_display_precision\":3,");
    }
    if (!strcmp(id, i_flow)) {
        sb_add(&s, "\"suggested_display_precision\":1,");
    }
    if (is_number(e)) {
        snprintf(t, sizeof(t), "%s/%s/set", base, id);
        sb_kv(&s, "command_topic", t);
        const number_limits_t *lim = find_limits(id);
        if (lim) {
            sb_add(&s, "\"min\":%.3f,\"max\":%.3f,\"step\":%.3f,", (double)lim->min, (double)lim->max, (double)lim->step);
        }
        sb_add(&s, "\"mode\":\"box\",");
    }
    add_device(&s);
    if (s.len >= s.cap) {
        ESP_LOGW(TAG, "discovery payload too long: %s", id);
        return;
    }
    mqtt_mgr_publish(topic, buf, 1, true);
}

/* ---------- OTA: кнопка запуска сервера обновления и его состояние ---------- */

#define OTA_ID "ota"        /* команда: <base>/ota/set = PRESS; состояние: <base>/ota/state, <base>/ota/attributes */

static void publish_ota_discovery(void) {
    const settings_t *c = settings_get();
    const char *base = mqtt_mgr_base_topic();
    char topic[200], t[256], uid[96], buf[1100];

    /* кнопка */
    snprintf(topic, sizeof(topic), "%s/button/%s/%s/config", c->mqtt_discovery_topic, c->hostname, OTA_ID);
    snprintf(uid, sizeof(uid), "%s_%s", c->hostname, OTA_ID);
    sb_t s = { buf, sizeof(buf), 0 };
    sb_add(&s, "{");
    sb_kv(&s, "name", "Firmware update");
    sb_kv(&s, "unique_id", uid);
    snprintf(t, sizeof(t), "%s/%s/set", base, OTA_ID);
    sb_kv(&s, "command_topic", t);
    sb_kv(&s, "payload_press", "PRESS");
    snprintf(t, sizeof(t), "%s/status", base);
    sb_kv(&s, "availability_topic", t);
    sb_kv(&s, "entity_category", "config");
    sb_kv(&s, "icon", "mdi:cloud-upload");
    add_device(&s);
    if (s.len >= s.cap) ESP_LOGW(TAG, "ota button discovery too long");
    else mqtt_mgr_publish(topic, buf, 1, true);

    /* состояние сервера: ON/OFF, в атрибутах - ссылка и PIN */
    snprintf(topic, sizeof(topic), "%s/binary_sensor/%s/%s_server/config", c->mqtt_discovery_topic, c->hostname, OTA_ID);
    snprintf(uid, sizeof(uid), "%s_%s_server", c->hostname, OTA_ID);
    s = (sb_t){ buf, sizeof(buf), 0 };
    sb_add(&s, "{");
    sb_kv(&s, "name", "Firmware update server");
    sb_kv(&s, "unique_id", uid);
    snprintf(t, sizeof(t), "%s/%s/state", base, OTA_ID);
    sb_kv(&s, "state_topic", t);
    snprintf(t, sizeof(t), "%s/%s/attributes", base, OTA_ID);
    sb_kv(&s, "json_attributes_topic", t);
    sb_add(&s, "\"payload_on\":\"ON\",\"payload_off\":\"OFF\",");
    snprintf(t, sizeof(t), "%s/status", base);
    sb_kv(&s, "availability_topic", t);
    sb_kv(&s, "entity_category", "diagnostic");
    sb_kv(&s, "icon", "mdi:server-network");
    add_device(&s);
    if (s.len >= s.cap) ESP_LOGW(TAG, "ota server discovery too long");
    else mqtt_mgr_publish(topic, buf, 1, true);
}

static void publish_ota_state(void) {
    const char *base = mqtt_mgr_base_topic();
    bool on = ota_update_is_active();
    char t[256], v[160], ip[20];
    snprintf(t, sizeof(t), "%s/%s/state", base, OTA_ID);
    mqtt_mgr_publish(t, on ? "ON" : "OFF", 1, true);
    if (on && wifi_mgr_ip(ip, sizeof(ip)) == ESP_OK) {
        snprintf(v, sizeof(v), "{\"url\":\"http://%s/update\",\"user\":\"%s\",\"pin\":\"%s\"}", ip, OTA_USER, ota_update_pin());
    } else {
        strlcpy(v, "{}", sizeof(v));
    }
    snprintf(t, sizeof(t), "%s/%s/attributes", base, OTA_ID);
    mqtt_mgr_publish(t, v, 0, false);       /* PIN не retained */
}

static void on_ota_state(bool active) {
    (void)active;
    publish_ota_state();
}

static void handle_ota_command(const char *val) {
    if (strcmp(val, "PRESS") != 0) return;
    water_counter_data_t wd;
    if (water_counter_get(&wd) != ESP_OK || !wd.restored || wd.provisional) {
        /* перезагрузка после OTA при неподтвержденном значении может потерять счет */
        ESP_LOGW(TAG, "ota refused: counter is not restored/confirmed yet, try again in a minute");
        return;
    }
    esp_err_t e = ota_update_start();
    ESP_LOGI(TAG, "ota start -> %s", esp_err_to_name(e));
}

static void publish_all_discovery(void) {
    for (size_t i = 0; i < GENERAL_ENTITY_COUNT; i++) {
        publish_discovery(GENERAL_ENTITIES[i]);
    }
    publish_ota_discovery();
}

/* ---------- Команды из HA ---------- */

static bool parse_num(const char *s, double *out) {
    char *end;
    double v = strtod(s, &end);
    if (end == s || !isfinite(v)) return false;
    *out = v;
    return true;
}

static void handle_command(const char *id, const char *val) {
    double v;
    if (!parse_num(val, &v)) {
        ESP_LOGW(TAG, "bad value '%s' for %s", val, id);
        return;
    }
    settings_t s = *settings_get();
    esp_err_t e = ESP_ERR_INVALID_ARG;
    bool force_water = false;

    if (is_set_total(id)) {
        /* подгонка под табло прибора: м3 (3 знака) из HA -> литры; счёт продолжается от них.
           Состояние "Set total" не публикуется и больше не трогается до следующей коррекции. */
        e = water_counter_set_m3(v);
        if (e == ESP_OK) {
            force_water = true;
        }
    } else if (!strcmp(id, i_lpp)) {
        if (v >= WATER_LPP_MIN && v <= WATER_LPP_MAX) {
            uint32_t k = (uint32_t)(v + 0.5);
            e = water_counter_set_lpp(k);       /* накопленные литры не меняются, меняется вес будущих импульсов */
            if (e == ESP_OK) {
                s.liters_per_pulse = k;
                e = settings_save(&s);
                force_water = true;             /* вес импульса входит в атрибуты */
            }
        }
    } else if (!strcmp(id, i_debounce) || !strcmp(id, i_rearm)) {
        bool is_db = !strcmp(id, i_debounce);
        double lo = is_db ? WATER_DEBOUNCE_MIN : WATER_REARM_MIN;
        double hi = is_db ? WATER_DEBOUNCE_MAX : WATER_REARM_MAX;
        if (v >= lo && v <= hi) {
            uint16_t k = (uint16_t)(v + 0.5);
            uint16_t db = is_db ? k : s.debounce_ms;
            uint16_t ra = is_db ? s.rearm_ms : k;
            if (ra < db) {
                ra = db;
            }
            e = water_counter_set_timing(db, ra);
            if (e == ESP_OK) {
                s.debounce_ms = db;
                s.rearm_ms = ra;
                e = settings_save(&s);
            }
        }
    } else if (!strcmp(id, i_diag_per)) {
        if (v >= 60 && v <= 3600) {
            s.diag_period_s = (uint16_t)(v + 0.5);
            e = settings_save(&s);
        }
    } else if (!strcmp(id, i_stat_per)) {
        if (v >= STATS_PERIOD_MIN_S && v <= STATS_PERIOD_MAX_S) {
            s.stats_period_s = (uint32_t)(v + 0.5);
            e = settings_save(&s);
        }
    } else {
        return;
    }
    ESP_LOGI(TAG, "command %s=%s -> %s", id, val, esp_err_to_name(e));

    char out[40];
    if (!is_set_total(id) && get_general(id, out, sizeof(out))) {
        pub_state(id, out, true);               /* вернуть фактическое значение в HA (при отказе - прежнее) */
    }
    if (force_water) {
        publish_liters(true);                   /* ручное изменение публикуем сразу */
    }
}

static void restore_liters(const char *digits) {
    char *end;
    unsigned long long liters = strtoull(digits, &end, 10);
    if (end == digits || liters > UINT32_MAX) {
        return;
    }
    /* применяется один раз за запуск; повторная доставка вернёт ESP_ERR_INVALID_STATE */
    if (water_counter_restore((uint32_t)liters) == ESP_OK) {
        ESP_LOGI(TAG, "restored from MQTT: %llu L", liters);
    }
}

static void on_message(const char *topic, const char *data, int len) {
    (void)len;
    const char *base = mqtt_mgr_base_topic();
    size_t bl = strlen(base);
    if (strncmp(topic, base, bl) != 0 || topic[bl] != '/') {
        return;
    }
    const char *rest = topic + bl + 1;

    /* восстановление: атрибуты основного сенсора, ключ "liters" */
    char want[40];
    snprintf(want, sizeof(want), "%s/attributes", i_water);
    if (strcmp(rest, want) == 0) {
        const char *p = strstr(data, "\"" LITERS_KEY "\":");
        if (p) {
            restore_liters(p + strlen("\"" LITERS_KEY "\":"));
        }
        return;
    }

    const char *slash = strchr(rest, '/');
    if (!slash || strcmp(slash, "/set") != 0) {
        return;
    }
    char id[40];
    size_t il = (size_t)(slash - rest);
    if (il == 0 || il >= sizeof(id)) {
        return;
    }
    memcpy(id, rest, il);
    id[il] = '\0';
    if (strcmp(id, OTA_ID) == 0) {
        handle_ota_command(data);
        return;
    }
    handle_command(id, data);
}

/* Запасной вариант: если retained-значение не пришло (первый запуск или оно удалено), берем начальные показания
 * из настроек. Чтобы не принять за "нет значения" обрыв связи, отсчет начинается только после SUBACK на подписку
 * атрибутов и сбрасывается при потере соединения. Порядок:
 *   1) SUBACK -> ждем RESTORE_WAIT_US (retained приходит сразу за SUBACK);
 *   2) значение не пришло -> base = initial_liters, но предварительно (provisional, не публикуется);
 *   3) еще RESTORE_CONFIRM_WAIT_US при живом соединении -> значение подтверждается и публикуется.
 * Пока значение предварительное, пришедшее retained-значение заменяет его (см. water_counter_restore). */
#define RESTORE_WAIT_US         (5ULL * 1000000ULL)
#define RESTORE_CONFIRM_WAIT_US (10ULL * 1000000ULL)

static esp_timer_handle_t s_restore_tm;
static volatile uint8_t s_fb_stage;     /* 0 - ждем retained, 1 - предварительное значение применено */
static int s_sub_id = -1;               /* msg_id подписки на атрибуты, -1 - нет */

static void restore_timer_cb(void *arg) {
    (void)arg;
    if (!mqtt_mgr_is_connected()) {
        s_fb_stage = 0;
        return;
    }
    if (s_fb_stage == 0) {
        /* для уже восстановленного счетчика вернет ESP_ERR_INVALID_STATE - это нормально */
        water_counter_restore_fallback(settings_get()->initial_liters);
        s_fb_stage = 1;
        esp_timer_start_once(s_restore_tm, RESTORE_CONFIRM_WAIT_US);
    } else {
        water_counter_confirm();
        s_fb_stage = 0;
    }
}

static void restore_timer_stop(void) {
    if (s_restore_tm) {
        esp_timer_stop(s_restore_tm);
    }
    s_fb_stage = 0;
}

static void restore_timer_arm(void) {
    if (!s_restore_tm) {
        const esp_timer_create_args_t ta = { .callback = restore_timer_cb, .name = "water_fb" };
        if (esp_timer_create(&ta, &s_restore_tm) != ESP_OK) {
            return;
        }
    }
    restore_timer_stop();
    esp_timer_start_once(s_restore_tm, RESTORE_WAIT_US);
}

static void on_subscribed(int msg_id) {
    if (msg_id >= 0 && msg_id == s_sub_id) {
        s_sub_id = -1;
        restore_timer_arm();
    }
}

static void on_disconnected(void) {
    restore_timer_stop();
    s_sub_id = -1;
}

static void on_connected(void) {
    char t[256];
    restore_timer_stop();
    snprintf(t, sizeof(t), "%s/+/set", mqtt_mgr_base_topic());
    mqtt_mgr_subscribe(t, 1);
    snprintf(t, sizeof(t), "%s/%s/attributes", mqtt_mgr_base_topic(), i_water);
    s_sub_id = mqtt_mgr_subscribe(t, 1);
    if (settings_get()->mqtt_auto_discovery) {
        publish_all_discovery();
    }
    s_pub_have = false;
    s_flow_have = false;
    publish_all_states();   /* без подтвержденного значения литры пропускаются */
    publish_ota_state();
}

/* ---------- Счётчик и периодическая диагностика ---------- */

/* Вызывается из задачи счётчика при изменении литров, расхода или коррекции */
static void on_water(const water_counter_data_t *d, void *arg) {
    (void)arg;
    if (!d->restored || d->provisional || !mqtt_mgr_is_connected()) {
        return;
    }
    publish_liters(false);      /* литры: только если изменились */
    publish_flow(false);        /* расход: только если изменился */
}

static void ha_task(void *arg) {
    (void)arg;
    for (;;) {
        uint32_t p = settings_get()->diag_period_s;
        vTaskDelay(pdMS_TO_TICKS(p * 1000UL));
        if (mqtt_mgr_is_connected()) {
            publish_diag();
        }
    }
}

esp_err_t ha_discovery_start(void) {
    mqtt_mgr_set_callbacks(on_connected, on_message);
    mqtt_mgr_set_link_callbacks(on_subscribed, on_disconnected);
    if (settings_get()->mqtt_host[0] == '\0') {
        return ESP_OK;
    }
    water_counter_set_callback(on_water, NULL);
    ota_update_set_state_cb(on_ota_state);
    return xTaskCreate(ha_task, "ha", 6144, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
