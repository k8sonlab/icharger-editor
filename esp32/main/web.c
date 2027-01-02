#include "web.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "api.h"
#include "app.h"
#include "ble.h"
#include "capture.h"
#include "config.h"
#include "mqtt_link.h"
#include "update.h"
#include "wifi.h"

#define BODY_MAX 16384

// The settings that are only read at the start, as they were then.
static char started_ssid[33], started_password[65], started_name[33];
static bool started_bluetooth;

static bool needs_restart(void) {
  return strcmp(started_ssid, config.wifi_ssid) || strcmp(started_password, config.wifi_password) || strcmp(started_name, config.name)
    || started_bluetooth != config.bluetooth
    || wifi_password_waits();
}

/** Without an admin password yet, the page is open: there is nothing to protect. */
static bool allowed(httpd_req_t *req) {
  if (!config.admin_password[0]) return true;
  char given[200] = "", expected[200], plain[80];
  httpd_req_get_hdr_value_str(req, "Authorization", given, sizeof given);
  int n = snprintf(plain, sizeof plain, "admin:%s", config.admin_password);
  strcpy(expected, "Basic ");
  size_t length = 0;
  mbedtls_base64_encode((unsigned char *)expected + 6, sizeof expected - 6, &length, (const unsigned char *)plain, (size_t)n);
  if (!strcmp(given, expected)) return true;
  vTaskDelay(pdMS_TO_TICKS(500)); // slows down guessing
  httpd_resp_set_status(req, "401 Unauthorized");
  httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"iCharger bridge\"");
  httpd_resp_sendstr(req, "Sign in as admin");
  return false;
}

/** A browser sends a signed-in password with a form from any site, so a form from elsewhere is refused. */
static bool same_site(httpd_req_t *req) {
  char origin[96] = "", host[80] = "";
  if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof origin) == ESP_ERR_NOT_FOUND) return true;
  httpd_req_get_hdr_value_str(req, "Host", host, sizeof host);
  if (!strncmp(origin, "http://", 7) && !strcmp(origin + 7, host)) return true;
  httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Sent from another site");
  return false;
}

// A page is put together from many small pieces. They are gathered, because each chunk that is sent costs several
// writes to the socket. One buffer is enough: the web server runs its handlers in one task.
static char gathered[1024];
static size_t gathered_length;

static void flush(httpd_req_t *req) {
  // An empty chunk is how a chunked answer ends, so nothing is not sent.
  if (gathered_length) httpd_resp_send_chunk(req, gathered, gathered_length);
  gathered_length = 0;
}

static void add(httpd_req_t *req, const char *text, size_t length) {
  if (length > sizeof gathered - gathered_length) flush(req);
  if (length > sizeof gathered) {
    httpd_resp_send_chunk(req, text, length);
    return;
  }
  memcpy(gathered + gathered_length, text, length);
  gathered_length += length;
}

static void chunk(httpd_req_t *req, const char *text) { add(req, text, strlen(text)); }

/** Sends what is left and ends the answer. */
static esp_err_t finish(httpd_req_t *req) {
  flush(req);
  return httpd_resp_send_chunk(req, NULL, 0);
}

/** Text that may hold anything, for use in HTML. */
static void escaped(httpd_req_t *req, const char *s) {
  for (; *s; s++) {
    if (*s == '&') chunk(req, "&amp;");
    else if (*s == '<') chunk(req, "&lt;");
    else if (*s == '>') chunk(req, "&gt;");
    else if (*s == '"') chunk(req, "&quot;");
    else add(req, s, 1);
  }
}

static void input(httpd_req_t *req, const char *label, const char *name, const char *type, const char *value, const char *hint) {
  chunk(req, "<label>");
  chunk(req, label);
  chunk(req, "<input name=\"");
  chunk(req, name);
  chunk(req, "\" type=\"");
  chunk(req, type);
  chunk(req, "\" value=\"");
  escaped(req, value);
  chunk(req, "\" placeholder=\"");
  chunk(req, hint);
  chunk(req, "\"></label>");
}

// The colours, cards and buttons of icharger-editor.k8sonlab.eu (web/style.css). Everything is in the page, with the
// device's own fonts, so it also works on the setup network, which has no internet.
// The dark colours, for a dark system unless Light is chosen, and for when Dark is chosen.
#define DARK "color-scheme:dark;--bg:#11171b;--panel:#1a2329;--ink:#e3eaee;--soft:#9fb0ba;--line:#33424b;--accent:#55c3d6;" \
  "--on-accent:#08262c;--pick:#20393f;--warm:#f0b454;--warm-bg:#33291a"

static const char STYLE[] =
  "<style>:root{color-scheme:light dark;--bg:#eef1f3;--panel:#fff;--ink:#17232b;--soft:#53646f;--line:#cfd8dd;--accent:#0b6e7f;"
  "--on-accent:#fff;--pick:#dcecef;--warm:#8a5200;--warm-bg:#fff5e2;font:16px/1.45 system-ui,-apple-system,\"Segoe UI\",Roboto,sans-serif}"
  "@media(prefers-color-scheme:dark){:root:not([data-theme=light]){" DARK "}}"
  ":root[data-theme=light]{color-scheme:light}:root[data-theme=dark]{" DARK "}"
  "*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--ink)}"
  "header{display:flex;flex-wrap:wrap;gap:.3rem .7rem;align-items:center;padding:.7rem 1.25rem;background:var(--panel);border-bottom:1px solid var(--line)}"
  "header svg{width:2rem;height:2rem;fill:var(--accent)}header span{color:var(--soft);overflow-wrap:anywhere}header select{width:auto;margin:0 0 0 auto}"
  "main{display:grid;grid-template-columns:minmax(0,1fr);gap:1rem;max-width:36rem;margin:0 auto;padding:1.25rem}"
  "h1,h2,p{margin:0}h1{font-size:1.1rem}h2{font-size:1.05rem}a{color:var(--accent)}"
  "section,details{margin:0;padding:1.1rem 1.2rem;min-width:0;background:var(--panel);border:1px solid var(--line);border-radius:10px}"
  "section,details>div,form{display:grid;grid-template-columns:minmax(0,1fr);gap:.7rem}form{gap:1rem}"
  "summary{font-weight:600;font-size:1.05rem;cursor:pointer}details>div{margin-top:.8rem}"
  "label{display:block}input,select,textarea,button{font:inherit;color:inherit}"
  "input:not([type=checkbox]),select,textarea{display:block;width:100%;margin-top:.2rem;padding:.45rem .6rem;border:1px solid var(--line);border-radius:6px;background:var(--bg)}"
  "input[type=checkbox]{width:1.1rem;height:1.1rem;accent-color:var(--accent);flex:none;margin:.2rem 0 0}.check{display:flex;gap:.6rem}"
  "button{justify-self:start;padding:.5rem .9rem;border:1px solid var(--line);border-radius:6px;background:var(--panel);cursor:pointer}button:hover{border-color:var(--accent)}"
  ".primary{background:var(--accent);border-color:var(--accent);color:var(--on-accent);font-weight:600}"
  ":focus-visible{outline:3px solid var(--accent);outline-offset:2px}"
  "dl{display:grid;grid-template-columns:max-content minmax(0,1fr);gap:.35rem 1rem;margin:0}dt{color:var(--soft)}dd{margin:0;overflow-wrap:anywhere}"
  ".state{display:inline-block;padding:0 .6rem;border:1px solid var(--accent);border-radius:12px;background:var(--pick);font-size:.9rem}"
  ".state.off{border:1px dashed var(--line);background:none;color:var(--soft)}"
  ".note{color:var(--soft);font-size:.9rem}.care{padding:.6rem .8rem;border-radius:6px;background:var(--warm-bg);color:var(--warm);font-size:.9rem}"
  "</style>";

// Light, dark, or as the system has it, like web/theme.ts. The choice stays in this browser. It is applied before
// the page is drawn.
static const char THEME[] =
  "<script>function theme(v){const d=document.documentElement.dataset;if(v=='light'||v=='dark')d.theme=v;else delete d.theme}"
  "function choose(v){theme(v);try{localStorage.setItem('theme',v)}catch(e){}}"
  "let chosen='auto';try{chosen=localStorage.getItem('theme')||chosen}catch(e){}theme(chosen)</script>";

// The icon of the site (web/public/icon.svg).
static const char ICON[] =
  "<svg viewBox=\"0 0 32 32\" aria-hidden=true><rect x=3 y=8 width=23 height=16 rx=3 /><rect x=27 y=13 width=3 height=6 rx=1 />"
  "<path d=\"M16 10l-6 7h4l-1 5 6-7h-4z\" style=\"fill:var(--panel)\"/></svg>";

/** A line of the status list, with its value in a pill: filled when all is well, dashed when it is not. */
static void status(httpd_req_t *req, const char *what, const char *value, bool good) {
  chunk(req, "<dt>");
  chunk(req, what);
  chunk(req, good ? "</dt><dd><span class=state>" : "</dt><dd><span class=\"state off\">");
  escaped(req, value);
  chunk(req, "</span></dd>");
}

/** A group of settings that opens on a click. A closed one is sent with the form all the same. */
static void group(httpd_req_t *req, const char *title, bool open) {
  chunk(req, open ? "<details open><summary>" : "<details><summary>");
  chunk(req, title);
  chunk(req, "</summary><div>");
}

static const char GROUP_END[] = "</div></details>";

static void page_start(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  chunk(req, "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\"><title>iCharger bridge</title>");
  chunk(req, STYLE);
  chunk(req, THEME);
  chunk(req, "<header>");
  chunk(req, ICON);
  chunk(req, "<h1>iCharger bridge</h1><span>");
  escaped(req, config.name);
  chunk(req, "</span><select id=theme aria-label=\"Light or dark mode\" onchange=choose(this.value)><option value=auto>Theme: Auto</option>"
    "<option value=light>Theme: Light</option><option value=dark>Theme: Dark</option></select></header>"
    "<script>document.getElementById('theme').value=chosen=='light'||chosen=='dark'?chosen:'auto'</script><main>");
}

/** The Time line of the status list. The server is asked again every hour, so three hours without it mean it stopped. */
static bool time_synced(void) {
  int age = app_time_age();
  return wifi_connected() && age >= 0 && age < 3 * 3600;
}

/** Why the time is not synced. */
static void time_warning(httpd_req_t *req) {
  int age = app_time_age();
  chunk(req, "<p class=care>Time: ");
  if (!wifi_connected())
    chunk(req, "There is no Wi-Fi yet.");
  else {
    escaped(req, config.ntp_server);
    chunk(req, age < 0 ? " has not answered yet." : " has not answered for over 3 hours.");
  }
  if (time(NULL) <= 1700000000) chunk(req, " MQTT messages carry no time until the time server answers.");
  chunk(req, "</p>");
}

static esp_err_t page(httpd_req_t *req) {
  if (!allowed(req)) return ESP_OK;
  page_start(req);
  if (strstr(req->uri, "?saved")) chunk(req, "<p class=care role=status>Saved.</p>");
  if (needs_restart())
    chunk(req, "<section><p class=care>The new Wi-Fi settings, device name, Bluetooth switch and password of the own Wi-Fi are used after a restart.</p>"
      "<form method=post action=/restart><button class=primary>Restart now</button></form></section>");
  chunk(req, "<section><h2>Status</h2><dl>");
  status(req, "Wi-Fi", wifi_connected() ? "connected" : "not connected", wifi_connected());
  status(req, "MQTT", !config.mqtt ? "off" : mqtt_connected() ? "connected" : "not connected", config.mqtt && mqtt_connected());
  status(req, "Website", !config.remote ? "off" : api_in_use() ? "connected" : "not connected", api_in_use());
  // Switched on but not started yet, or what stands in the way of being found.
  const char *hidden = !config.bluetooth ? NULL : !started_bluetooth ? "after a restart" : ble_problem();
  char listed[64];
  snprintf(listed, sizeof listed, "visible as %s", ble_name());
  bool used = config.bluetooth && ble_in_use(); // told even when nothing more can connect
  status(req, "Bluetooth", !config.bluetooth ? "off" : used ? "connected" : hidden ? hidden : listed, config.bluetooth && (used || !hidden));
  const char *paired = config.bluetooth ? ble_pairing() : NULL;
  if (paired) status(req, "Last pairing", paired, !strcmp(paired, "worked"));
  bool timed = time_synced(); // read once: the answer may arrive meanwhile
  status(req, "Time", timed ? "synced" : "not synced", timed);
  status(req, "Charger", app_charger_text(), strcmp(app_charger_text(), "none") && strcmp(app_charger_text(), "not answering"));
  chunk(req, "<dt>Version</dt><dd>");
  escaped(req, esp_app_get_description()->version);
  chunk(req, "</dd></dl>");
  const char *why = mqtt_problem(); // read once: the client's task may connect meanwhile
  if (why) {
    chunk(req, "<p class=care>MQTT: ");
    escaped(req, wifi_connected() ? why : "There is no Wi-Fi yet");
    chunk(req, "</p>");
  }
  if (!timed) time_warning(req);
  chunk(req, "<form method=post action=/read><button>Read memories now</button></form>"
    "<p class=note>Every channel must be ready. Leave the charger's screen alone while it reads.</p></section>");
  group(req, "New charger model", !strcmp(app_charger_text(), "unknown model"));
  chunk(req, "<p>Saves what the charger answers into one file, to send to whoever adds your model to the editor. It holds the "
    "model, versions, charger settings, live values and your memories with their names, but not the serial number.</p>"
    "<p class=care>Disconnect all batteries, leave the charger on its main screen and do not touch it until the file is saved.</p>"
    "<form method=post action=/capture><button class=primary>Save a capture file</button></form>");
  chunk(req, GROUP_END);
  chunk(req, "<form method=post action=/save>");
  group(req, "Network", !config.wifi_ssid[0]);
  input(req, "Device name, as your router lists it", "name", "text", config.name, DEFAULT_NAME);
  input(req, "Wi-Fi name (2.4 GHz)", "ssid", "text", config.wifi_ssid, "");
  input(req, "Wi-Fi password", "wpass", "password", "", config.wifi_password[0] ? "unchanged" : "");
  chunk(req, GROUP_END);
  group(req, "MQTT", false);
  chunk(req, "<label>Send to MQTT <select name=mqtt><option value=on>On</option><option value=off");
  if (!config.mqtt) chunk(req, " selected");
  chunk(req, ">Off</option></select></label>");
  input(req, "MQTT server", "uri", "text", config.mqtt_uri, "mqtt://192.168.1.10:1883 or mqtts://host:8883");
  input(req, "MQTT user", "muser", "text", config.mqtt_user, "");
  input(req, "MQTT password", "mpass", "password", "", config.mqtt_password[0] ? "unchanged" : "");
  input(req, "Topic prefix", "prefix", "text", config.mqtt_prefix, "icharger");
  chunk(req, "<label>CA certificate, only for a server with a private one (PEM)<textarea name=ca rows=4>");
  escaped(req, config.mqtt_ca);
  chunk(req, "</textarea></label>");
  chunk(req, GROUP_END);
  group(req, "Website control over network", false);
  chunk(req, "<p class=note>Bluetooth does not need this: it has its own switch, under Bluetooth.</p>");
  chunk(req, "<label class=check><input type=checkbox name=remote value=1");
  if (config.remote) chunk(req, " checked");
  chunk(req, "><span>Let the website use the charger over your network, with this page's password</span></label>"
    "<p class=care>Whoever has the password can then start and stop channels and change memories and the charger setup. "
    "If the network drops during a charge, the website cannot stop it: the charger goes on by its own settings.</p>"
    "<p class=note>On the editor, press Connect over network and give this bridge's IP address, user admin and the password.</p>");
  chunk(req, GROUP_END);
  group(req, "Bluetooth", false);
  chunk(req, "<label class=check><input type=checkbox name=ble value=1");
  if (config.bluetooth) chunk(req, " checked");
  chunk(req, "><span>Let the website use the charger over Bluetooth, with a PIN and this page's password</span></label>");
  input(req, "Bluetooth name, as your phone lists it", "bname", "text", config.ble_name, config.name);
  input(req, "Bluetooth PIN, six digits", "bpin", "password", "", config.ble_pin[0] ? "unchanged" : "");
  chunk(req, "<p class=care>Whoever has the PIN and the password, within radio range, can then start and stop channels and "
    "change memories and the charger setup. If Bluetooth drops during a charge, the website cannot stop it: the charger goes "
    "on by its own settings.</p>"
    "<p class=note>This does not need website control over network. Pair from the editor: open configmycharger.app/manage.html "
    "and press Connect over Bluetooth. Your phone or computer asks for the PIN the first time. "
    "Changing the PIN forgets the paired devices.</p>");
  chunk(req, GROUP_END);
  group(req, "Charger and time", false);
  input(req, "Time server (NTP), name or address", "ntp", "text", config.ntp_server, "pool.ntp.org");
  char seconds[8];
  snprintf(seconds, sizeof seconds, "%d", config.poll_seconds);
  input(req, "Seconds between live values", "poll", "number", seconds, "2");
  chunk(req, "<label class=check><input type=checkbox name=auto value=1");
  if (config.auto_read) chunk(req, " checked");
  chunk(req, "><span>Also read the memories when a charger is plugged in and idle</span></label>");
  chunk(req, "<label class=check><input type=checkbox name=cmds value=1");
  if (config.commands) chunk(req, " checked");
  chunk(req, "><span>Take commands from MQTT (stop and clear a channel, read memories, restart). Anyone who can publish to "
    "your server can then send them</span></label>");
  chunk(req, GROUP_END);
  group(req, "This page", !config.admin_password[0]);
  input(req, "Password for this page (user: admin, 8 to 63 characters) and for the bridge's own Wi-Fi", "admin", "password", "", config.admin_password[0] ? "unchanged" : "required");
  chunk(req, GROUP_END);
  chunk(req, "<button class=primary>Save</button></form>");
  group(req, "Backup", false);
  chunk(req, "<p><a href=/backup>Download the settings</a>. The file holds your Wi-Fi, MQTT and page passwords "
    "in readable form, so keep it private.</p><p class=care>This page is plain HTTP, so use it on a network you trust.</p>"
    "<label>Restore from a backup file <input type=file id=file></label><button onclick=restore()>Restore and restart</button></div></details>"
    // The file is what the settings form sends, so it goes to the same place and is checked the same way.
    "<script>async function restore(){const f=document.getElementById('file').files[0];if(!f)return alert('Choose the file first');"
    "const r=await fetch('/save?restart',{method:'POST',body:await f.text()});alert(await r.text())}</script>");
  if (config.admin_password[0] && update_possible()) {
    group(req, "Update", false);
    chunk(req, "<label>Update file of a release (ends in -update.bin) <input type=file id=program accept=.bin></label>"
      "<button onclick=update()>Update and restart</button><p id=sending class=note></p></div></details>"
      "<script>async function update(){const f=document.getElementById('program').files[0];if(!f)return alert('Choose the file first');"
      "const s=document.getElementById('sending');s.textContent='Sending. Keep the bridge powered.';"
      "try{const r=await fetch('/update',{method:'POST',body:f});alert(await r.text())}"
      "catch(e){alert('The upload stopped. The bridge keeps the version it has.')}s.textContent=''}</script>");
  }
  chunk(req, "<form method=post action=/restart><button>Restart the bridge</button></form>");
  // Someone who signed in and got this page can reach the bridge, so a new version is fit to stay.
  if (config.admin_password[0]) update_confirm();
  chunk(req, "</main>");
  return finish(req);
}

static void decode(char *s) {
  char *to = s;
  for (; *s; s++) {
    if (*s == '+') *to++ = ' ';
    else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
      const char hex[3] = { s[1], s[2], 0 };
      *to++ = (char)strtol(hex, NULL, 16);
      s += 2;
    } else *to++ = *s;
  }
  *to = 0;
}

/** A host name: letters, digits and hyphens, with no hyphen at either end. */
static bool host_name(const char *s) {
  size_t n = strlen(s);
  if (!n || s[0] == '-' || s[n - 1] == '-') return false;
  for (; *s; s++)
    if (!isalnum((unsigned char)*s) && *s != '-') return false;
  return true;
}

/** The decoded value of one form field. False when it is missing or too long for `out`. */
static bool form_value(const char *body, const char *name, char *out, size_t size) {
  size_t n = strlen(name);
  for (const char *at = body; at; at = strchr(at, '&'), at = at ? at + 1 : NULL) {
    if (strncmp(at, name, n) || at[n] != '=') continue;
    size_t length = strcspn(at + n + 1, "&");
    char *value = strndup(at + n + 1, length);
    if (!value) return false;
    decode(value);
    bool fits = strlen(value) < size;
    if (fits) strcpy(out, value);
    free(value);
    return fits;
  }
  return false;
}

/** Whether the form sent the field at all, also empty. */
static bool has_field(const char *body, const char *name) {
  size_t n = strlen(name);
  for (const char *at = body; at; at = strchr(at, '&'), at = at ? at + 1 : NULL)
    if (!strncmp(at, name, n) && at[n] == '=') return true;
  return false;
}

static esp_err_t refuse(httpd_req_t *req, const char *why) {
  httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, why);
  return ESP_OK;
}

static esp_err_t restarting(httpd_req_t *req, const char *answer) {
  httpd_resp_sendstr(req, answer);
  vTaskDelay(pdMS_TO_TICKS(1000));
  esp_restart();
  return ESP_OK;
}

static bool pin_ok(const char *pin) {
  if (strlen(pin) != 6 || strspn(pin, "0123456789") != 6) return false;
  return strcmp(pin, "123456") && strspn(pin + 1, (char[]){ pin[0], 0 }) != 5;
}

static esp_err_t save(httpd_req_t *req) {
  if (!allowed(req) || !same_site(req)) return ESP_OK;
  if (req->content_len >= BODY_MAX) return refuse(req, "Too long");
  char *body = malloc(req->content_len + 1);
  config_t *next = malloc(sizeof *next);
  if (!body || !next) {
    free(body);
    free(next);
    return ESP_FAIL;
  }
  for (size_t got = 0; got < req->content_len;) {
    int n = httpd_req_recv(req, body + got, req->content_len - got);
    if (n <= 0) {
      free(body);
      free(next);
      return ESP_FAIL;
    }
    got += (size_t)n;
  }
  body[req->content_len] = 0;
  *next = config;
  const char *problem = NULL;
  bool restore = strstr(req->uri, "?restart") != NULL;
  char secret[65], number[8];
#define TEXT(name, field) do { if (!form_value(body, name, next->field, sizeof next->field)) problem = "A value is missing or too long"; } while (0)
#define SECRET(name, field) do { \
    if (!form_value(body, name, secret, sizeof secret)) problem = "A password is too long"; \
    else if (secret[0]) strcpy(next->field, secret); \
  } while (0)
  TEXT("ssid", wifi_ssid);
  TEXT("uri", mqtt_uri);
  TEXT("muser", mqtt_user);
  TEXT("prefix", mqtt_prefix);
  TEXT("ntp", ntp_server);
  TEXT("ca", mqtt_ca);
  SECRET("wpass", wifi_password);
  SECRET("mpass", mqtt_password);
  SECRET("admin", admin_password);
  // Without the field, as in a backup from before Bluetooth, the PIN stays.
  if (has_field(body, "bpin")) {
    if (!form_value(body, "bpin", secret, sizeof secret) || (secret[0] && !pin_ok(secret))) problem = "The Bluetooth PIN: six digits, not all the same and not 123456";
    else if (secret[0]) strcpy(next->ble_pin, secret);
  }
  next->bluetooth = form_value(body, "ble", number, sizeof number);
  // Empty is allowed: the device name is used then. Without the field, as in an older backup, the name stays.
  if (has_field(body, "bname") && !form_value(body, "bname", next->ble_name, sizeof next->ble_name))
    problem = "The Bluetooth name: up to 29 characters";
  // Without the field, as in a backup from before there was a name, it stays.
  if (has_field(body, "name")) TEXT("name", name);
  // A password is not carried over to another network, or kept without a user.
  form_value(body, "wpass", secret, sizeof secret);
  if (!secret[0] && strcmp(next->wifi_ssid, config.wifi_ssid)) next->wifi_password[0] = 0;
  if (!next->mqtt_user[0]) next->mqtt_password[0] = 0;
  next->poll_seconds = form_value(body, "poll", number, sizeof number) ? atoi(number) : 0;
  next->auto_read = form_value(body, "auto", number, sizeof number);
  next->commands = form_value(body, "cmds", number, sizeof number);
  next->remote = form_value(body, "remote", number, sizeof number);
  // Without the field, as in a backup from before the switch, it stays on.
  next->mqtt = !form_value(body, "mqtt", number, sizeof number) || strcmp(number, "off");
  size_t prefix = strlen(next->mqtt_prefix);
  if (!next->ntp_server[0]) strcpy(next->ntp_server, "pool.ntp.org");
  if (!next->name[0]) strcpy(next->name, DEFAULT_NAME);
  if (!problem && !host_name(next->name)) problem = "The device name: up to 32 letters, digits or -, not starting or ending with -";
  // A bridge used over Bluetooth alone needs no Wi-Fi: its page stays on its own network.
  if (!problem && !next->wifi_ssid[0] && !next->bluetooth) problem = "Give the Wi-Fi name";
  if (!problem && next->bluetooth && !next->ble_pin[0]) problem = "Give a Bluetooth PIN of six digits";
  if (!problem && next->mqtt && strncmp(next->mqtt_uri, "mqtt://", 7) && strncmp(next->mqtt_uri, "mqtts://", 8)) problem = "The server starts with mqtt:// or mqtts://";
  if (!problem && (!prefix || next->mqtt_prefix[prefix - 1] == '/' || strpbrk(next->mqtt_prefix, "+#"))) problem = "The prefix may not be empty, end in / or hold + or #";
  if (!problem && (next->poll_seconds < 1 || next->poll_seconds > 60)) problem = "Seconds: 1 to 60";
  if (!problem && (strlen(next->admin_password) < 8 || strlen(next->admin_password) > 63)) problem = "The page password needs 8 to 63 characters";
  if (!problem) {
    bool password = strcmp(next->admin_password, config.admin_password);
    bool pin = strcmp(next->ble_pin, config.ble_pin);
    bool renamed = strcmp(next->ble_name, config.ble_name) || strcmp(next->name, config.name);
    bool sign_out = !next->remote || password;
    bool ble_out = !next->bluetooth || password || pin;
    app_apply(next);
    if (sign_out) api_sign_out();
    if (ble_out) ble_sign_out();
    if (pin) ble_forget();
    if (renamed) ble_rename();
    if (!config_save()) problem = "Could not store the settings";
  }
  free(body);
  free(next);
  if (problem) return refuse(req, problem);
  if (restore) return restarting(req, "Restored. The bridge restarts now.");
  // A moment for the MQTT server to answer, so that the page shows how it went.
  for (int i = 0; i < 60 && config.mqtt && wifi_connected() && !mqtt_connected() && !mqtt_problem(); i++) vTaskDelay(pdMS_TO_TICKS(50));
  httpd_resp_set_status(req, "303 See Other");
  httpd_resp_set_hdr(req, "Location", "/?saved");
  return httpd_resp_send(req, NULL, 0);
}

static esp_err_t restart(httpd_req_t *req) {
  if (!allowed(req) || !same_site(req)) return ESP_OK;
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  return restarting(req, "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width\"><meta http-equiv=refresh content=\"15;url=/\">"
    "<p style=\"font-family:system-ui,sans-serif\">The bridge restarts now. This page opens again in a few seconds. "
    "On a new network the bridge has another address.</p>");
}

/** `name=value` as a form sends it. */
static void pair(httpd_req_t *req, const char *name, const char *value) {
  chunk(req, name);
  chunk(req, "=");
  for (const unsigned char *s = (const unsigned char *)value; *s; s++) {
    char code[4];
    if (isalnum(*s) || strchr("-._", *s)) snprintf(code, sizeof code, "%c", *s);
    else snprintf(code, sizeof code, "%%%02X", *s);
    chunk(req, code);
  }
  chunk(req, "&");
}

/** All settings, passwords included, in a file that the restore button sends back to /save. */
static esp_err_t backup(httpd_req_t *req) {
  if (!allowed(req)) return ESP_OK;
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=icharger-bridge-backup.txt");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  pair(req, "name", config.name);
  pair(req, "ssid", config.wifi_ssid);
  pair(req, "wpass", config.wifi_password);
  pair(req, "mqtt", config.mqtt ? "on" : "off");
  pair(req, "uri", config.mqtt_uri);
  pair(req, "muser", config.mqtt_user);
  pair(req, "mpass", config.mqtt_password);
  pair(req, "prefix", config.mqtt_prefix);
  pair(req, "ntp", config.ntp_server);
  pair(req, "ca", config.mqtt_ca);
  pair(req, "admin", config.admin_password);
  if (config.auto_read) pair(req, "auto", "1");
  if (config.commands) pair(req, "cmds", "1");
  if (config.remote) pair(req, "remote", "1");
  if (config.bluetooth) pair(req, "ble", "1");
  pair(req, "bpin", config.ble_pin);
  pair(req, "bname", config.ble_name);
  char seconds[8];
  snprintf(seconds, sizeof seconds, "%d", config.poll_seconds);
  pair(req, "poll", seconds);
  return finish(req);
}

static esp_err_t update(httpd_req_t *req) {
  if (!allowed(req) || !same_site(req)) return ESP_OK;
  // Without a password of its own the page is open to anyone on the setup network.
  const char *problem = config.admin_password[0] ? NULL : "Set a password for this page first";
  if (!problem && app_channel_running()) problem = "A channel is running. Update when both are done";
  problem = update_receive(req, problem);
  if (problem) return refuse(req, problem);
  httpd_resp_sendstr(req, "Updated. The bridge restarts now. Open this page again within three minutes.");
  vTaskDelay(pdMS_TO_TICKS(1000));
  esp_restart();
  return ESP_OK;
}

static esp_err_t read_memories(httpd_req_t *req) {
  if (!allowed(req) || !same_site(req)) return ESP_OK;
  app_read_memories();
  httpd_resp_set_status(req, "303 See Other");
  httpd_resp_set_hdr(req, "Location", "/");
  return httpd_resp_send(req, NULL, 0);
}

/** What the charger answers, as a file: see core/capture.h. */
static esp_err_t capture(httpd_req_t *req) {
  if (!allowed(req) || !same_site(req)) return ESP_OK;
  char *file = malloc(IC_CAPTURE_SIZE);
  if (!file) return ESP_FAIL;
  int id = 0;
  const char *problem = app_capture(file, IC_CAPTURE_SIZE, &id);
  if (problem) {
    free(file);
    return refuse(req, problem);
  }
  char disposition[64];
  snprintf(disposition, sizeof disposition, "attachment; filename=icharger-capture-%d.json", id);
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Content-Disposition", disposition);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  esp_err_t sent = httpd_resp_send(req, file, HTTPD_RESP_USE_STRLEN);
  free(file);
  return sent;
}

void web_start(void) {
  strcpy(started_ssid, config.wifi_ssid);
  strcpy(started_password, config.wifi_password);
  strcpy(started_name, config.name);
  started_bluetooth = config.bluetooth;
  httpd_config_t c = HTTPD_DEFAULT_CONFIG();
  c.stack_size = 8192;
  c.lru_purge_enable = true;
  c.close_fn = api_closed;
  httpd_handle_t server;
  ESP_ERROR_CHECK(httpd_start(&server, &c));
  const httpd_uri_t routes[] = {
    { .uri = "/", .method = HTTP_GET, .handler = page },
    { .uri = "/save", .method = HTTP_POST, .handler = save },
    { .uri = "/read", .method = HTTP_POST, .handler = read_memories },
    { .uri = "/capture", .method = HTTP_POST, .handler = capture },
    { .uri = "/backup", .method = HTTP_GET, .handler = backup },
    { .uri = "/update", .method = HTTP_POST, .handler = update },
    { .uri = "/restart", .method = HTTP_POST, .handler = restart },
  };
  for (size_t i = 0; i < sizeof routes / sizeof *routes; i++) ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
  api_register(server);
}
