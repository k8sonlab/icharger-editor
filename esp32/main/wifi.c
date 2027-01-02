#include "wifi.h"
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "ble.h"
#include "config.h"

static const char *TAG = "wifi";
#define FALL_BACK_S 30 // without the configured network, until the bridge opens its own
static volatile bool connected, own_network, kept; // kept: the own network was asked for with the button
static char address[16];
static esp_timer_handle_t retry, give_up, asked;

static char opened_with[64]; // the password the own network was last opened with

/** The page's password, once there is one: the default is the same on every board. 64 characters would be read as a key. */
static const char *own_password(void) {
  size_t length = strlen(config.admin_password);
  return length >= 8 && length <= 63 ? config.admin_password : SETUP_PASSWORD;
}

static void set_mode(bool setup_network) {
  own_network = setup_network;
  ESP_ERROR_CHECK(esp_wifi_set_mode(setup_network ? (config.wifi_ssid[0] ? WIFI_MODE_APSTA : WIFI_MODE_AP) : WIFI_MODE_STA));
  if (!setup_network) return;
  wifi_config_t ap = { .ap = { .max_connection = 2, .authmode = WIFI_AUTH_WPA2_PSK } };
  snprintf(opened_with, sizeof opened_with, "%s", own_password());
  memcpy(ap.ap.password, opened_with, strlen(opened_with));
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
  ap.ap.ssid_len = (uint8_t)snprintf((char *)ap.ap.ssid, sizeof ap.ap.ssid, "icharger-bridge-%02x%02x", mac[4], mac[5]);
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
  ESP_LOGI(TAG, "Own network %s, page at http://192.168.4.1", (char *)ap.ap.ssid);
}

static bool joined(void) {
  wifi_sta_list_t list;
  return own_network && esp_wifi_ap_get_sta_list(&list) == ESP_OK && list.num > 0;
}

/**
 * Looks for the configured network, and closes the bridge's own once it is back. Neither happens while someone is on
 * the own network: the radio is shared, so searching would disturb them, and closing it would cut them off. One asked
 * for with the button stays open.
 */
static void connect(void *unused) {
  if (joined()) esp_timer_start_once(retry, 10 * 1000000ULL);
  else if (!connected) esp_wifi_connect();
  else if (own_network && !kept) set_mode(false);
}

static void fall_back(void *unused) { if (!connected && !own_network) set_mode(true); }

// Switched off, it closes at once when the configured network is there. Otherwise it is still needed.
static void toggle(void *unused) {
  kept = !kept;
  if (kept && !own_network) set_mode(true);
  else if (!kept && own_network && connected) set_mode(false);
}

static void on_event(void *unused, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    if (connected) esp_timer_start_once(give_up, FALL_BACK_S * 1000000ULL);
    connected = false;
    // Trying often would disturb a phone that is about to join the own network.
    esp_timer_stop(retry);
    esp_timer_start_once(retry, (own_network ? 30 : 3) * 1000000ULL);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    snprintf(address, sizeof address, IPSTR, IP2STR(&((ip_event_got_ip_t *)data)->ip_info.ip));
    connected = true;
    esp_timer_stop(give_up);
    esp_timer_stop(retry);
    connect(NULL);
    ESP_LOGI(TAG, "Connected, setup page at http://%s", address);
  }
}

void wifi_start(void) {
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  // Set before the address is asked for, so that the DHCP server lists the bridge under this name.
  ESP_ERROR_CHECK(esp_netif_set_hostname(esp_netif_create_default_wifi_sta(), config.name));
  esp_netif_create_default_wifi_ap();
  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
  const esp_timer_create_args_t a = { .callback = connect, .name = "retry" }, b = { .callback = fall_back, .name = "give_up" },
    c = { .callback = toggle, .name = "asked" };
  ESP_ERROR_CHECK(esp_timer_create(&a, &retry));
  ESP_ERROR_CHECK(esp_timer_create(&b, &give_up));
  ESP_ERROR_CHECK(esp_timer_create(&c, &asked));

  set_mode(!config.wifi_ssid[0]);
  if (config.wifi_ssid[0]) {
    wifi_config_t sta = { 0 };
    // A 32-character name fills the field without a zero at its end.
    memcpy(sta.sta.ssid, config.wifi_ssid, strnlen(config.wifi_ssid, sizeof sta.sta.ssid));
    memcpy(sta.sta.password, config.wifi_password, strnlen(config.wifi_password, sizeof sta.sta.password));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    esp_timer_start_once(give_up, FALL_BACK_S * 1000000ULL);
  }
  ESP_ERROR_CHECK(esp_wifi_start());
  // Set when it is known whether Bluetooth runs: see main.c.
}

// With the radio dozing between beacons, every request of the website would wait for the next one.
// Bluetooth shares the radio, which then has to doze (the driver stops the board otherwise).
void wifi_power_save(void) {
  ESP_ERROR_CHECK(esp_wifi_set_ps(config.remote && !ble_running() ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM));
}

// On the timers' task, like the rest that switches the own network.
void wifi_own_toggle(void) { esp_timer_start_once(asked, 1000); }

bool wifi_connected(void) { return connected; }

bool wifi_password_waits(void) { return own_network && strcmp(opened_with, own_password()); }

void wifi_status(char *ip, size_t size, int *rssi) {
  wifi_ap_record_t ap;
  *rssi = connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
  snprintf(ip, size, "%s", connected ? address : "");
}
