# BK7258 网络适配切片

## 已实现：Wi-Fi STA

`bili_wifi_bk.c` 包装 BK SDK STA 配置、启动、断开和 IPv4 状态：

- `bk_wifi_sta_set_config()` / `bk_wifi_sta_start()` 配置并启动 STA。
- `EVENT_WIFI_STA_CONNECTED`、`EVENT_WIFI_STA_DISCONNECTED` 更新链路状态。
- `EVENT_NETIF_GOT_IP4` 和 `bk_netif_get_ip4_config(NETIF_IF_STA, ...)` 确认 DHCP 完成。
- 密码不写日志；加入接口同步等待 STA IPv4，默认超时 20 秒。

需在 `bk_init()` 后调用 `bili_wifi_bk_init()` 或直接调用 `bili_wifi_bk_join()`。当前接口面向单个应用任务串行调用，没有为并发 join/disconnect 增加互斥保护；UI/worker 应通过一条命令队列串行化网络状态修改。

## HTTP(S) 适配器：直连 GET

`bili_http_bk.c` 提供同步 HTTP/1.1 GET，支持 HTTP 和 HTTPS、额外请求头、Range、超时和流式 body 回调。body 分块只在回调期间有效；状态码通过结果结构返回，非 2xx 状态本身不视为传输错误。返回值为 0 或负 errno；回调返回非零值会立即停止并原样返回。

HTTP socket 使用 lwIP `ioctl(FIONBIO)` 开启非阻塞。不要把 FreeRTOS/POSIX 的 `O_NONBLOCK` 传给 lwIP `fcntl`：两套标志值不同，lwIP 会以 `ENOSYS`（38）拒绝 `F_SETFL`。该冲突曾导致首页请求显示 `failed(-38)`，当前实现已改用 `FIONBIO`。

实现使用 lwIP BSD socket 直接连接，并用 SDK mbedTLS 做 HTTPS。HTTPS 必须显式启用 `verify_tls` 且提供 CA PEM；握手采用 `MBEDTLS_SSL_VERIFY_REQUIRED`，通过 `mbedtls_ssl_set_hostname()` 校验 URL 主机名，并在请求及 body 转发前检查证书验证结果。验证回调逐张检查对端证书的有效期，时间来源为 BK `time()`/RTC；RTC 早于 2020 年或无法转换时按验证失败处理。当前 AP 配置启用了 NTP→RTC 同步，但适配器不会等待 NTP；调用方应确保 RTC 已校准后再请求 HTTPS。API 层的 `time_now` 回调目前只供 WBI 签名使用，不会传给 TLS 校验。CA 缺失、解析失败或证书/主机名/有效期验证失败均会拒绝请求。HTTP 响应按 `Content-Length`、chunked 或连接关闭解析，解码后的 body 流式交给调用者；chunk-size、扩展、trailer 及 chunk-data 分隔符均要求 CRLF，裸 LF 或不配对 CR 会报文错误。HTTPS 只有收到 TLS `close_notify` 才按正常 EOF 交给 HTTP 解析器；未带 `close_notify` 的 TLS EOF 作为连接截断失败。额外头每行必须以 CRLF 结束，`Host`、`Range`、`Content-Length`、`Transfer-Encoding`、`Connection` 和 `Expect` 字段由适配器保留。

超时默认 15 秒，覆盖 socket 连接、TLS 和 socket I/O；SDK 的同步 `getaddrinfo()` 名称解析本身不受该截止时间中断。请求、响应与 TLS 工作区都在 heap 分配，包含 TLS 的 API worker 建议至少使用 8 KiB 栈并在目标板测量高水位。代理、CONNECT 隧道、重定向、跨任务取消 token、连接复用和异步 API 尚未实现；body 回调返回非零值可以终止当前同步请求。AP CMake 已登记适配器/解析器并依赖 `psa_mbedtls` 和 `lwip_intf_v2_1`，项目启用了 NTP→RTC 同步；本轮没有运行构建或设备联调。

解析器来自上游 `YuzukiHD/zephyr-components/bilibili-tv/src/net/http_parse.c` 并在本地适配，保留 Apache-2.0 SPDX 及来源说明。
