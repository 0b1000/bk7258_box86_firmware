# Bilibili API primitives

These files are imported from `YuzukiHD/zephyr-components/bilibili-tv` at commit
`68c5c095afd97371ad00a4ee592718e0bbc9624b` under Apache-2.0. The upstream copyright
notices are retained; see `LICENSE.upstream`.

Included modules:

- `json.*`: read-only JSON traversal and string decoding.
- `md5.*`, `wbi.*`: WBI signing primitives.
- `bili_parse.*`: Bilibili response and video metadata parsing.
- `inflate.*`: streaming raw-DEFLATE decoder for danmaku payloads.

`bili_api_bk.*` is the BK-side API client adaptation. Its endpoint coverage currently includes
recommendations, popular videos, search results, trending words, page-list CID lookup, and the
360P play URL. It uses the implemented direct HTTP(S) transport contract in
`bilibili/platform/net/bili_http_bk.h`; `bili_worker.c` connects recommendations, popular videos,
and search results to the home UI from one serialized RTOS worker. Wi-Fi credentials are supplied
through `app wifi <ssid> [psk]`, and API calls wait for NTP to set the RTC to UTC before TLS or WBI
operations. A separate cover path uses `bili_cover_url()` and the same verified direct HTTPS
transport to stream JPEG files into the SD cache; image decoding stays in the LVGL layer.
The player loads public Protobuf danmaku segments in a background task. The decoder supports scrolling, top and bottom comments. The login/account APIs and followed-user feed remain unported.

The client is synchronous and intended for one serialized network worker. WBI time comes from a
caller-supplied epoch-seconds callback. Login cookies are supplied explicitly; the client may fetch
and retain the anonymous `buvid3`/`buvid4` pair after a risk response. HTTPS setup requires both
certificate verification and a CA PEM. Response bodies stream through the HTTP callback into a
single JSON buffer bounded by `BILI_API_BK_JSON_MAX_BYTES` (128 KiB by default); an oversized
response fails with `-EMSGSIZE` instead of growing the allocation.

The API client uses the same Apache-2.0 license and upstream attribution as the imported parser
modules. It removes the upstream Zephyr uptime, logging, account-storage, socket, and HTTP client
dependencies in favor of explicit configuration and the BK transport contract.

The imported primitive modules contain no Zephyr RTOS, socket, Wi-Fi, filesystem, or logging
calls. The upstream cover URL option was made project-local: `BILI_COVER_URL_HTTPS` defaults to `1`
and can be overridden with a compile definition. The upstream API client (`bili_api.c`) was not
imported; its HTTP, uptime, account, configuration, and logging dependencies are replaced by the
explicit BK-side adapter above.

Public includes should use `bilibili/api/<name>.h`. The source files include local headers directly.
