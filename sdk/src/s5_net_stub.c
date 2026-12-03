/* Luminol-S5D lean build: network / Bluetooth stack compiled out.
 *
 * The upstream Wi-Fi/SSH stack (s5_net.c + linux/s5netd + netssh.s5p) is not part of this build.
 * These stubs keep the S5CoreApi vtable layout identical to upstream (plugins built against the
 * upstream ABI still load), report "disabled" for every call, and cost nothing at boot or in the
 * uiTSK heartbeat.
 */
#include <stddef.h>
#include <stdint.h>
#include "s5_net_abi.h"
#include "s5_bt_abi.h"

void s5_net_init(void) {}
void s5_net_shutdown(void) {}
int  s5_net_set_enabled(int enable) { (void)enable; return S5_NET_ERR_DISABLED; }
int  s5_net_is_enabled(void) { return 0; }
int  s5_net_get_status(S5NetStatus *out) {
    if (out) {
        uint8_t *p = (uint8_t *)out;
        for (size_t i = 0; i < sizeof(*out); ++i) p[i] = 0u;
    }
    return S5_NET_ERR_DISABLED;
}
int  s5_net_tcp_listen(uint16_t port, s5_net_accept_cb on_accept, s5_net_event_cb on_event, void *ctx) {
    (void)port; (void)on_accept; (void)on_event; (void)ctx; return S5_NET_ERR_DISABLED;
}
int  s5_net_tcp_unlisten(int32_t listener_id) { (void)listener_id; return S5_NET_ERR_DISABLED; }
int  s5_net_tcp_connect(uint32_t ipv4_be, uint16_t port, s5_net_event_cb on_event, void *ctx) {
    (void)ipv4_be; (void)port; (void)on_event; (void)ctx; return S5_NET_ERR_DISABLED;
}
int  s5_net_tcp_send(int32_t conn_id, const void *data, uint32_t len) {
    (void)conn_id; (void)data; (void)len; return S5_NET_ERR_DISABLED;
}
int  s5_net_tcp_close(int32_t conn_id) { (void)conn_id; return S5_NET_ERR_DISABLED; }
int  s5_net_udp_open(uint16_t local_port, uint32_t flags, s5_net_udp_cb on_event, void *ctx) {
    (void)local_port; (void)flags; (void)on_event; (void)ctx; return S5_NET_ERR_DISABLED;
}
int  s5_net_udp_sendto(int32_t udp_id, uint32_t peer_ipv4_be, uint16_t peer_port,
                       const void *data, uint32_t len) {
    (void)udp_id; (void)peer_ipv4_be; (void)peer_port; (void)data; (void)len; return S5_NET_ERR_DISABLED;
}
int  s5_net_udp_close(int32_t udp_id) { (void)udp_id; return S5_NET_ERR_DISABLED; }
uint16_t s5_net_udp_get_port(int32_t udp_id) { (void)udp_id; return 0u; }
int  s5_net_wifi_ctrl(const S5NetWifiCtrlReq *req) { (void)req; return S5_NET_ERR_DISABLED; }
int  s5_net_send_phys(int32_t handle, const S5NetSendPhysDesc *desc) {
    (void)handle; (void)desc; return S5_NET_ERR_DISABLED;
}
void *s5_net_zc_tx_alloc(int32_t *out_slot) { if (out_slot) *out_slot = -1; return NULL; }
void  s5_net_zc_tx_free(int32_t slot_id) { (void)slot_id; }
int   s5_net_zc_tx_send_tcp(int32_t slot_id, int32_t conn_id, uint32_t len) {
    (void)slot_id; (void)conn_id; (void)len; return S5_NET_ERR_DISABLED;
}
int   s5_net_zc_tx_send_udp(int32_t slot_id, int32_t udp_id, uint32_t peer_ipv4_be,
                            uint16_t peer_port, uint32_t len) {
    (void)slot_id; (void)udp_id; (void)peer_ipv4_be; (void)peer_port; (void)len; return S5_NET_ERR_DISABLED;
}
int   s5_net_zc_rx_retain(const void *buf) { (void)buf; return S5_NET_ERR_DISABLED; }
void  s5_net_zc_rx_release(int32_t slot_id) { (void)slot_id; }
int   s5_net_poll(void) { return 0; }

int s5_bt_set_enabled(int enable, uint32_t flags) { (void)enable; (void)flags; return S5_NET_ERR_DISABLED; }
int s5_bt_get_status(S5BtStatus *out) {
    if (out) {
        uint8_t *p = (uint8_t *)out;
        for (size_t i = 0; i < sizeof(*out); ++i) p[i] = 0u;
    }
    return S5_NET_ERR_DISABLED;
}
int s5_bt_register_cb(s5_bt_event_cb on_event, void *ctx) { (void)on_event; (void)ctx; return S5_NET_ERR_DISABLED; }
int s5_bt_unregister_cb(int32_t handle) { (void)handle; return S5_NET_ERR_DISABLED; }
int s5_bt_hci_send(const uint8_t *h4_pkt, uint32_t len) { (void)h4_pkt; (void)len; return S5_NET_ERR_DISABLED; }
int s5_bt_scan_start(uint8_t active, uint16_t interval_ms, uint16_t window_ms, uint8_t mode) {
    (void)active; (void)interval_ms; (void)window_ms; (void)mode; return S5_NET_ERR_DISABLED;
}
int s5_bt_scan_stop(void) { return S5_NET_ERR_DISABLED; }
int s5_bt_adv_start(const char *name, const uint8_t *mfg_data, uint8_t mfg_len, uint16_t interval_ms) {
    (void)name; (void)mfg_data; (void)mfg_len; (void)interval_ms; return S5_NET_ERR_DISABLED;
}
int s5_bt_adv_raw(uint8_t connectable, uint16_t interval_ms,
                  const uint8_t *adv_data, uint8_t adv_len,
                  const uint8_t *scan_rsp, uint8_t scan_rsp_len) {
    (void)connectable; (void)interval_ms; (void)adv_data; (void)adv_len; (void)scan_rsp; (void)scan_rsp_len;
    return S5_NET_ERR_DISABLED;
}
int s5_bt_adv_stop(void) { return S5_NET_ERR_DISABLED; }
