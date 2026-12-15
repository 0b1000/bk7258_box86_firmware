/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_wifi_bk.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <components/event.h>
#include <components/netif.h>
#include <mbedtls/platform_util.h>
#include <modules/wifi.h>
#include <modules/wifi_types.h>
#include <os/os.h>

static volatile enum bili_wifi_state s_state = BILI_WIFI_DISCONNECTED;
static volatile int s_last_error;
static volatile bool s_stopping;
static bool s_events_registered;
static char s_ssid[WIFI_SSID_STR_LEN];
static beken_semaphore_t s_scan_done;

static bool sta_has_ipv4(void);

static bk_err_t wifi_event_cb(void *arg, event_module_t module, int id, void *data)
{
	(void)arg;
	(void)data;
	if (module != EVENT_MOD_WIFI) {
		return BK_OK;
	}

	if (id == EVENT_WIFI_SCAN_DONE) {
		(void)rtos_set_semaphore(&s_scan_done);
	} else if (id == EVENT_WIFI_STA_CONNECTED) {
		if (!s_stopping) {
			s_state = BILI_WIFI_CONNECTING; /* DHCP may still be pending. */
		}
	} else if (id == EVENT_WIFI_STA_DISCONNECTED) {
		s_state = BILI_WIFI_DISCONNECTED;
		if (!s_stopping && s_last_error == 0) {
			s_last_error = -ENETUNREACH;
		}
	}
	return BK_OK;
}

static bk_err_t netif_event_cb(void *arg, event_module_t module, int id, void *data)
{
	(void)arg;
	if (module == EVENT_MOD_NETIF && id == EVENT_NETIF_GOT_IP4 && data != NULL) {
		const netif_event_got_ip4_t *ip = (const netif_event_got_ip4_t *)data;
		if (ip->netif_if == NETIF_IF_STA && ip->ip[0] != '\0' && !s_stopping) {
			s_state = BILI_WIFI_CONNECTED;
			s_last_error = 0;
		}
	}
	return BK_OK;
}

int bili_wifi_bk_init(void)
{
	bk_err_t ret;
	if (s_events_registered) {
		return 0;
	}

	if (rtos_init_semaphore_ex(&s_scan_done, 1, 0) != BK_OK) {
		return -ENOMEM;
	}
	ret = bk_event_register_cb(EVENT_MOD_WIFI, EVENT_ID_ALL, wifi_event_cb, NULL);
	if (ret != BK_OK) {
		(void)rtos_deinit_semaphore(&s_scan_done);
		return -EIO;
	}
	ret = bk_event_register_cb(EVENT_MOD_NETIF, EVENT_ID_ALL, netif_event_cb, NULL);
	if (ret != BK_OK) {
		bk_event_unregister_cb(EVENT_MOD_WIFI, EVENT_ID_ALL, wifi_event_cb);
		(void)rtos_deinit_semaphore(&s_scan_done);
		return -EIO;
	}
	s_events_registered = true;
	/* SDK fast-connect may have obtained an address before this app registered its callbacks. */
	if (sta_has_ipv4()) {
		s_state = BILI_WIFI_CONNECTED;
		s_last_error = 0;
	}
	return 0;
}

static void add_network(struct bili_wifi_network networks[BILI_WIFI_SCAN_MAX], int *count,
			const wifi_scan_ap_info_t *ap)
{
	size_t len = strnlen(ap->ssid, sizeof(ap->ssid));
	if (len == 0 || len >= sizeof(ap->ssid)) {
		return;
	}
	bool secured = ap->security != WIFI_SECURITY_NONE;
	int index;
	for (index = 0; index < *count; index++) {
		if (networks[index].secured == secured && strcmp(networks[index].ssid, ap->ssid) == 0) {
			if (networks[index].rssi >= ap->rssi) {
				return;
			}
			break;
		}
	}
	if (index == BILI_WIFI_SCAN_MAX) {
		if (networks[index - 1].rssi >= ap->rssi) {
			return;
		}
		index--;
	} else if (index == *count) {
		(*count)++;
	}
	while (index > 0 && networks[index - 1].rssi < ap->rssi) {
		networks[index] = networks[index - 1];
		index--;
	}
	memcpy(networks[index].ssid, ap->ssid, len + 1);
	networks[index].rssi = ap->rssi;
	networks[index].secured = secured;
}

int bili_wifi_bk_scan(struct bili_wifi_network networks[BILI_WIFI_SCAN_MAX])
{
	wifi_scan_result_t results = {0};
	int ret = bili_wifi_bk_init();
	if (ret != 0) {
		return ret;
	}
	(void)rtos_get_semaphore(&s_scan_done, BEKEN_NO_WAIT);
	if (bk_wifi_scan_start(NULL) != BK_OK) {
		return -EIO;
	}
	if (rtos_get_semaphore(&s_scan_done, 8000) != BK_OK) {
		return -ETIMEDOUT;
	}
	if (bk_wifi_scan_get_result(&results) != BK_OK) {
		return -EIO;
	}
	int count = 0;
	for (int i = 0; i < results.ap_num; i++) {
		add_network(networks, &count, &results.aps[i]);
	}
	bk_wifi_scan_free_result(&results);
	return count;
}

static bool sta_has_ipv4(void)
{
	netif_ip4_config_t ip = {0};
	if (bk_netif_get_ip4_config(NETIF_IF_STA, &ip) != BK_OK) {
		return false;
	}
	return ip.ip[0] != '\0' && strcmp(ip.ip, "0.0.0.0") != 0;
}

int bili_wifi_bk_join(const char *ssid, const char *psk, uint32_t timeout_ms)
{
	wifi_sta_config_t config = WIFI_DEFAULT_STA_CONFIG();
	size_t ssid_len, psk_len;
	uint32_t start;
	bk_err_t ret;

	if (ssid == NULL || psk == NULL) {
		return -EINVAL;
	}
	ssid_len = strlen(ssid);
	psk_len = strlen(psk);
	if (ssid_len == 0 || ssid_len >= sizeof(config.ssid) || psk_len >= sizeof(config.password) ||
	    (psk_len != 0 && psk_len < 8)) {
		return -EINVAL;
	}
	if (timeout_ms == 0) {
		timeout_ms = 20000;
	}
	if (bili_wifi_bk_init() != 0) {
		return -EIO;
	}

	/* Stop an earlier STA session so a changed SSID/password takes effect. */
	s_stopping = true;
	(void)bk_wifi_sta_stop();
	s_stopping = false;

	memset(config.ssid, 0, sizeof(config.ssid));
	memset(config.password, 0, sizeof(config.password));
	memcpy(config.ssid, ssid, ssid_len);
	memcpy(config.password, psk, psk_len);
	config.security = psk_len == 0 ? WIFI_SECURITY_NONE : WIFI_SECURITY_AUTO;
	config.auto_reconnect_count = 0; /* Keep trying until explicitly disconnected. */
	config.disable_auto_reconnect_after_disconnect = false;

	snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
	s_state = BILI_WIFI_CONNECTING;
	s_last_error = 0;
	ret = bk_wifi_sta_set_config(&config);
	mbedtls_platform_zeroize(&config, sizeof(config));
	if (ret != BK_OK) {
		s_state = BILI_WIFI_FAILED;
		s_last_error = -EIO;
		return -EIO;
	}
	ret = bk_wifi_sta_start();
	if (ret != BK_OK) {
		s_state = BILI_WIFI_FAILED;
		s_last_error = -EIO;
		return -EIO;
	}

	start = rtos_get_time();
	while ((uint32_t)(rtos_get_time() - start) < timeout_ms) {
		if (s_state == BILI_WIFI_DISCONNECTED && s_last_error != 0) {
			break;
		}
		if (sta_has_ipv4()) {
			wifi_link_status_t link = {0};
			ret = bk_wifi_sta_get_link_status(&link);
			bool connected = ret == BK_OK &&
				(link.state == WIFI_LINKSTATE_STA_CONNECTED ||
				 link.state == WIFI_LINKSTATE_STA_GOT_IP) &&
				strncmp(link.ssid, ssid, sizeof(link.ssid)) == 0;
			mbedtls_platform_zeroize(&link, sizeof(link));
			if (connected) {
				s_state = BILI_WIFI_CONNECTED;
				s_last_error = 0;
				return 0;
			}
		}
		rtos_delay_milliseconds(200);
	}

	(void)bk_wifi_sta_disconnect();
	s_state = BILI_WIFI_FAILED;
	if (s_last_error == 0) {
		s_last_error = -ETIMEDOUT;
	}
	return s_last_error;
}

int bili_wifi_bk_disconnect(void)
{
	bk_err_t ret;
	if (s_state == BILI_WIFI_DISCONNECTED) {
		s_ssid[0] = '\0';
		s_last_error = 0;
		return 0;
	}
	s_stopping = true;
	ret = bk_wifi_sta_disconnect();
	if (ret != BK_OK) {
		/* A stopped or not-yet-started STA is already disconnected. */
		(void)bk_wifi_sta_stop();
	}
	s_ssid[0] = '\0';
	s_last_error = 0;
	s_state = BILI_WIFI_DISCONNECTED;
	s_stopping = false;
	return ret == BK_OK ? 0 : -EIO;
}

enum bili_wifi_state bili_wifi_bk_state(void)
{
	/* Keep the app state aligned if the SDK connected before event subscription. */
	if (sta_has_ipv4()) {
		s_state = BILI_WIFI_CONNECTED;
		s_last_error = 0;
	}
	return s_state;
}

int bili_wifi_bk_last_error(void)
{
	return s_last_error;
}

const char *bili_wifi_bk_current_ssid(void)
{
	return s_ssid;
}
