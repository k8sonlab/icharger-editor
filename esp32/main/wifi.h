// Joins the configured network. Without one, or when it cannot be joined, the bridge opens its own, for the setup page
// and for the web editor (website control).
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define SETUP_PASSWORD "icharger-setup" // of the bridge's own network, until the page has a password

void wifi_start(void);
/** No power saving while website control is on. */
void wifi_power_save(void);
/** Opens the own network beside the configured one and keeps it open, or ends that again. A restart ends it too. */
void wifi_own_toggle(void);
bool wifi_connected(void);
/** The own network is open with an earlier password: the new one needs a restart. */
bool wifi_password_waits(void);
/** The address and signal on the configured network; empty and 0 when not connected. */
void wifi_status(char *ip, size_t size, int *rssi);
