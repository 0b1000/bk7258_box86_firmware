/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_WIFI_BK_H_
#define BILI_WIFI_BK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <modules/wifi_types.h>

#define BILI_WIFI_SCAN_MAX 12

struct bili_wifi_credentials {
	char ssid[WIFI_SSID_STR_LEN];
	char psk[WIFI_PASSWORD_LEN];
};

struct bili_wifi_network {
	char ssid[WIFI_SSID_STR_LEN];
	int rssi;
	bool secured;
};

enum bili_wifi_state {
	BILI_WIFI_DISCONNECTED,
	BILI_WIFI_CONNECTING,
	BILI_WIFI_CONNECTED,
	BILI_WIFI_FAILED,
};

/* Call after bk_init(). Registers BK Wi-Fi and netif event callbacks once. */
int bili_wifi_bk_init(void);

/* Worker-only scan. Returns the number of unique networks or a negative errno. */
int bili_wifi_bk_scan(struct bili_wifi_network networks[BILI_WIFI_SCAN_MAX]);

/* Blocks until STA association and DHCP complete, or timeout_ms expires.
 * psk may be empty for an open network. Returns 0 or a negative errno.
 */
int bili_wifi_bk_join(const char *ssid, const char *psk, uint32_t timeout_ms);
int bili_wifi_bk_disconnect(void);
enum bili_wifi_state bili_wifi_bk_state(void);
int bili_wifi_bk_last_error(void);
const char *bili_wifi_bk_current_ssid(void);

#endif
