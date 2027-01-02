// iCharger bridge: reads a charger over USB and publishes what it reads to MQTT. See esp32/README.md.
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "driver/gpio.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "freertos/semphr.h"
#include "app.h"
#include "bridge.h"
#include "capture.h"
#include "config.h"
#include "mqtt_link.h"
#include "ble.h"
#include "remote.h"
#include "update.h"
#include "usb_link.h"
#include "web.h"
#include "wifi.h"

#define BOOT_BUTTON GPIO_NUM_0
#define CHARGER_TIMEOUT_MS 3000
#define ABOUT_EVERY_S 30

static TaskHandle_t bridge_task_handle;
static QueueHandle_t commands;
// What the other tasks and the bridge's task tell each other. The two cores see the atomic ones in the order they were
// written, so the data that goes with a flag is complete once the flag is seen.
static atomic_bool read_wanted, poll_now, relay_wanted, relay_ended, capture_wanted;
static atomic_bool channel_running, charger_open;
static atomic_uint looks; // rounds of the bridge's task
static _Atomic(const config_t *) new_settings;
static _Atomic(const char *) charger_text = "none"; // always points to text that stays
static atomic_uint synced_at; // seconds after the start, plus one; 0 = no answer from the time server yet
static SemaphoreHandle_t relayed, applied, captured;
static uint8_t relay_request[IC_REPORT_SIZE], relay_reply[IC_REPORT_SIZE];
static const char *relay_problem;
static char *capture_out;
static size_t capture_size;
static const char *capture_problem;
static int capture_id;

/** Wakes the bridge's task. */
static void wake_bridge(void) {
  if (bridge_task_handle) xTaskNotifyGive(bridge_task_handle);
}

// remote.c lets one report through at a time, whether it came over the network or Bluetooth.
const char *app_relay(const uint8_t *request, uint8_t *reply) {
  memcpy(relay_request, request, sizeof relay_request);
  relay_wanted = true;
  wake_bridge();
  xSemaphoreTake(relayed, portMAX_DELAY);
  memcpy(reply, relay_reply, sizeof relay_reply);
  return relay_problem;
}

void app_relay_end(void) {
  relay_ended = true;
  wake_bridge();
}

bool app_charger_plugged(void) { return charger_open; }

/** A read of the memories ends early for a request of the website, which may be a Stop. */
static bool relay_waiting(void) { return relay_wanted; }

void app_read_memories(void) {
  read_wanted = true;
  wake_bridge();
}

// Called by the web server's one task, as app_relay() is.
const char *app_capture(char *out, size_t size, int *device_id) {
  capture_out = out;
  capture_size = size;
  capture_wanted = true;
  wake_bridge();
  xSemaphoreTake(captured, portMAX_DELAY);
  *device_id = capture_id;
  return capture_problem;
}

const char *app_charger_text(void) { return charger_text; }

// Called by the web server's one task. The bridge's task does the work, because the MQTT client is its own.
void app_apply(const config_t *next) {
  new_settings = next;
  wake_bridge();
  xSemaphoreTake(applied, portMAX_DELAY);
}

bool app_channel_running(void) {
  if (remote_in_use(NULL)) return true; // the bridge may not be looking, so this counts as working
  uint32_t before = looks;
  poll_now = true;
  wake_bridge();
  // Two rounds: one may have been under way already. A charger that does not answer makes this give up.
  for (int i = 0; i < 100 && looks - before < 2; i++) {
    vTaskDelay(pdMS_TO_TICKS(50));
    if (looks - before == 1) {
      poll_now = true;
      wake_bridge();
    }
  }
  return channel_running;
}

/** Called by the MQTT client's task; the bridge's task runs the command. */
static void queue_command(const mqtt_command_t *command) {
  if (xQueueSend(commands, command, 0) == pdTRUE) wake_bridge();
}

static uint32_t seconds_up(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

static void time_synced(struct timeval *now) { synced_at = seconds_up() + 1; }

int app_time_age(void) {
  uint32_t at = synced_at;
  return at ? (int)(seconds_up() + 1 - at) : -1;
}

static void time_start(void) {
  esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG(config.ntp_server);
  sntp.sync_cb = time_synced;
  esp_netif_sntp_init(&sntp);
}

#define CHANGED(field) (strcmp(next->field, config.field) != 0)

/** Only what changed is started again. The Wi-Fi and the device name wait for a restart. */
static void apply(const config_t *next) {
  bool mqtt = next->mqtt != config.mqtt || next->commands != config.commands || CHANGED(mqtt_uri) || CHANGED(mqtt_user) ||
    CHANGED(mqtt_password) || CHANGED(mqtt_prefix) || CHANGED(mqtt_ca);
  bool time = CHANGED(ntp_server);
  // Both hold on to text in the settings, so they stop before it changes.
  if (mqtt) mqtt_stop();
  if (time) {
    esp_netif_sntp_deinit();
    synced_at = 0; // the new server has not answered
  }
  config = *next;
  if (time) time_start();
  if (mqtt) {
    xQueueReset(commands);
    mqtt_start(config.commands ? queue_command : NULL);
  }
  wifi_power_save();
}

static void about(void) {
  char ip[16], json[256];
  int rssi;
  wifi_status(ip, sizeof ip, &rssi);
  snprintf(json, sizeof json, "{\"version\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,\"uptime_s\":%lld,\"free_heap\":%lu,\"restart_reason\":%d}",
    esp_app_get_description()->version, ip, rssi, (long long)seconds_up(), (unsigned long)esp_get_free_heap_size(), (int)esp_reset_reason());
  mqtt_send(NULL, "bridge", json, true);
}

/** Records what the charger answers, for a model the editor does not know. */
static const char *capture(chg_bridge_t *bridge, int *device_id) {
  if (!bridge->attached) return "No charger is plugged in";
  if (remote_in_use(NULL)) return "The website is using the charger. Disconnect there first";
  time_t now = time(NULL);
  char created[24] = ""; // left empty without a clock, as on the bridge's own setup network
  if (now > 1700000000) strftime(created, sizeof created, "%Y-%m-%dT%H:%M:%SZ", gmtime(&now));
  char version[48];
  snprintf(version, sizeof version, "esp32 %s", esp_app_get_description()->version);
  json_t j;
  json_start(&j, capture_out, capture_size);
  // The model as the capture read it: the bridge may not have identified it.
  *device_id = chg_capture(&bridge->charger, version, created, &j);
  return j.overflow ? "The capture did not fit" : NULL;
}

/** The only task that talks to the charger and to MQTT. */
static void bridge_task(void *unused) {
  static chg_bridge_t bridge;
  chg_bridge_init(&bridge, mqtt_send, NULL);
  bridge.live_ms = config.poll_seconds * 1000;
  bridge.stopping = relay_waiting;
  chg_bridge_announce(&bridge);
  bool open = false, auto_pending = false;
  int64_t told = 0, polled = 0;
  for (;;) {
    chg_link_t link;
    if (open && usb_link_gone()) {
      usb_link_close();
      chg_bridge_detach(&bridge);
      open = false;
    }
    if (!open && usb_link_open(&link)) {
      open = true;
      polled = 0;
      auto_pending = config.auto_read;
      chg_bridge_attach(&bridge, link, CHARGER_TIMEOUT_MS);
    }
    if (new_settings) {
      apply(new_settings);
      new_settings = NULL;
      auto_pending = auto_pending && config.auto_read; // switched off while a charger was still busy
      bridge.live_ms = config.poll_seconds * 1000;
      poll_now = true;
      told = 0;
      xSemaphoreGive(applied);
    }
    // A browser that left is cleaned up before the next one's request: its lock must not undo the new one's unlock.
    // The request is looked for first, so that one that came after an end cannot be seen without it.
    bool wanted = relay_wanted;
    if (atomic_exchange(&relay_ended, false)) {
      chg_bridge_relay_end(&bridge);
    }
    if (wanted) {
      relay_wanted = false;
      relay_problem = chg_bridge_relay(&bridge, relay_request, relay_reply);
      xSemaphoreGive(relayed);
    }
    if (capture_wanted) {
      capture_wanted = false;
      capture_problem = capture(&bridge, &capture_id);
      xSemaphoreGive(captured);
    }
    mqtt_command_t command;
    while (xQueueReceive(commands, &command, 0) == pdTRUE) {
      chg_bridge_command(&bridge, command.name, command.payload);
      int seconds = (int)(bridge.live_ms / 1000);
      if (seconds != config.poll_seconds) {
        config.poll_seconds = seconds;
        config_save();
      }
      if (bridge.restart) {
        mqtt_catch_up();
        vTaskDelay(pdMS_TO_TICKS(1000)); // the answer goes out first
        esp_restart();
      }
    }
    // A request of the website wakes this task too, so the time of the last look says when the next one is due.
    bool due = poll_now || !polled || esp_timer_get_time() - polled >= config.poll_seconds * 1000000LL;
    if (atomic_exchange(&read_wanted, false)) {
      auto_pending = false;
      chg_bridge_read_memories(&bridge);
    } else if (due) {
      poll_now = false;
      polled = esp_timer_get_time();
      if (open && !chg_bridge_poll(&bridge)) {
        // Silent for too long: open the connection again.
        usb_link_close();
        chg_bridge_detach(&bridge);
        open = false;
        vTaskDelay(pdMS_TO_TICKS(3000));
      }
      channel_running = chg_bridge_running(&bridge);
      looks++;
    }
    charger_open = open;
    if (open && auto_pending && !remote_in_use(NULL) && chg_bridge_idle(&bridge)) {
      auto_pending = false;
      chg_bridge_read_memories(&bridge);
    }
    charger_text = !open ? "none" : !bridge.responding ? "not answering" : bridge.model ? bridge.model->name : "unknown model";
    if (!told || esp_timer_get_time() - told > ABOUT_EVERY_S * 1000000LL) {
      told = esp_timer_get_time();
      about();
    }
    if (wifi_connected()) update_confirm();
    mqtt_catch_up();
    if (!relay_wanted) { // one may have come while the charger was being read
      int64_t left = polled + config.poll_seconds * 1000000LL - esp_timer_get_time();
      // A tick more, so that a wait shorter than one is not no wait at all, which would spin until the look is due.
      ulTaskNotifyTake(pdTRUE, left > 0 ? pdMS_TO_TICKS(left / 1000) + 1 : pdMS_TO_TICKS(100));
    }
  }
}

/**
 * One short press reads the memories, two switch the bridge's own Wi-Fi on or off; holding it for five seconds erases
 * the settings.
 */
static void button_task(void *unused) {
  gpio_config_t pin = { .pin_bit_mask = 1ULL << BOOT_BUTTON, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
  ESP_ERROR_CHECK(gpio_config(&pin));
  int held = 0, released = 0, presses = 0; // times in steps of 50 ms
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(50));
    if (!gpio_get_level(BOOT_BUTTON)) {
      if (++held == 100) {
        config_erase();
        esp_restart();
      }
      continue;
    }
    if (held >= 40) presses = 0; // held too long to count, and let go too early to erase
    else if (held) {
      presses++;
      released = 0;
    }
    held = 0;
    // The second press has half a second to begin.
    if (presses && ++released > 10) {
      if (presses == 1) app_read_memories();
      else wifi_own_toggle();
      presses = 0;
    }
  }
}

void app_main(void) {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
  config_load();
  update_watch();
  remote_start();
  wifi_start();
  if (config.bluetooth) ble_start();
  wifi_power_save();
  time_start();
  commands = xQueueCreate(8, sizeof(mqtt_command_t));
  relayed = xSemaphoreCreateBinary();
  applied = xSemaphoreCreateBinary();
  captured = xSemaphoreCreateBinary();
  mqtt_start(config.commands ? queue_command : NULL);
  usb_start();
  xTaskCreate(bridge_task, "bridge", 10240, NULL, 5, &bridge_task_handle);
  xTaskCreate(button_task, "button", 3072, NULL, 4, NULL);
  web_start();
}
