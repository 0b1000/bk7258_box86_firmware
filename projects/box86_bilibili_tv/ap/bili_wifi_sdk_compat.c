/* SPDX-License-Identifier: Apache-2.0 */

/* The AP SDK's LWIP port references these legacy helpers, but their
 * implementations exist only in the CP Wi-Fi component in this SDK revision.
 */
#include <bk_private/bk_wifi.h>

void wifi_netif_call_status_cb_when_sta_dhcp_timeout(void)
{
	FUNC_1PARAM_PTR callback = bk_wlan_get_status_cb();
	wifi_linkstate_reason_t info;

	if (callback == NULL) {
		return;
	}

	info = mhdr_get_station_status();
	info.state = WIFI_LINKSTATE_STA_DISCONNECTED;
	info.reason_code = WIFI_REASON_DHCP_TIMEOUT;
	callback(&info);
}

void wifi_netif_notify_sta_disconnect(void)
{
	/* Match the CP implementation for the IPv4-only configuration used here. */
	(void)bk_wifi_sta_disconnect();
}
