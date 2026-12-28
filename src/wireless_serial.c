#include "wireless_serial.h"
#include "ota_updater.h"

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040

#include "net_secrets.h"
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/cyw43_arch.h"
#include "lwip/tcp.h"
#include "lwip/ip4_addr.h"
#include "spsc_ring.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define CLI_RX_RING_SIZE        512   // Must be power of 2
#define TELEMETRY_TX_RING_SIZE  4096  // Must be power of 2

// Shared SPSC Ring Buffers in SRAM
// rx_ring: Core 0 (Producer - USB CDC & Wi-Fi) -> Core 1 (Consumer - Turntable CLI)
// tx_ring: Core 1 (Producer - Turntable Engine)  -> Core 0 (Consumer - USB CDC & Wi-Fi)
static uint8_t rx_storage[CLI_RX_RING_SIZE];
static uint8_t tx_storage[TELEMETRY_TX_RING_SIZE];
static spsc_ring_t rx_ring;
static spsc_ring_t tx_ring;

static volatile bool rings_initialized = false;
static volatile bool client_connected = false;
static volatile bool wifi_connected = false;
static char current_ip_str[20] = "0.0.0.0";

static struct tcp_pcb *listen_pcb = NULL;
static struct tcp_pcb *client_pcb = NULL;

static void close_client(struct tcp_pcb *tpcb)
{
    if (!tpcb) return;
    tcp_arg(tpcb, NULL);
    tcp_recv(tpcb, NULL);
    tcp_err(tpcb, NULL);
    tcp_sent(tpcb, NULL);
    tcp_close(tpcb);
    if (tpcb == client_pcb) {
        client_pcb = NULL;
        client_connected = false;
    }
}

static void tcp_client_err(void *arg, err_t err)
{
    (void)arg;
    (void)err;
    client_pcb = NULL;
    client_connected = false;
}

static err_t tcp_client_sent(void *arg, struct tcp_pcb *tpcb, u16_t len)
{
    (void)arg;
    (void)tpcb;
    (void)len;
    return ERR_OK;
}

static err_t tcp_client_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (!p) {
        // Remote client closed connection
        close_client(tpcb);
        return ERR_OK;
    }

    if (err != ERR_OK) {
        pbuf_free(p);
        return err;
    }

    // Push incoming payload to Core 1 CLI Rx ring
    struct pbuf *cur = p;
    while (cur != NULL) {
        const uint8_t *data = (const uint8_t *)cur->payload;
        uint16_t len = cur->len;

        spsc_ring_write(&rx_ring, data, len);
        cur = cur->next;
    }

    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t tcp_server_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !newpcb) {
        return ERR_VAL;
    }

    // If an existing client was connected, disconnect it to allow new connection
    if (client_pcb) {
        close_client(client_pcb);
    }

    client_pcb = newpcb;
    client_connected = true;

    // Disable Nagle's algorithm for interactive terminal responsiveness
    tcp_nagle_disable(newpcb);
    tcp_arg(newpcb, NULL);
    tcp_recv(newpcb, tcp_client_recv);
    tcp_err(newpcb, tcp_client_err);
    tcp_sent(newpcb, tcp_client_sent);

    const char *welcome =
        "\r\n=========================================\r\n"
        "  Mitsubishi LT-5V Wireless CLI (v" LIT5V_FIRMWARE_VERSION ")   \r\n"
        "=========================================\r\n"
        "Connected to wireless serial bridge.\r\n"
        "Type '?' or 'help' for commands.\r\n\r\n> ";

    tcp_write(newpcb, welcome, strlen(welcome), TCP_WRITE_FLAG_COPY);
    tcp_output(newpcb);

    return ERR_OK;
}

static bool start_tcp_listener(void)
{
    if (listen_pcb) return true;

    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb) return false;

    err_t bind_err = tcp_bind(pcb, IP_ANY_TYPE, WIRELESS_SERIAL_PORT);
    if (bind_err != ERR_OK) {
        tcp_close(pcb);
        return false;
    }

    listen_pcb = tcp_listen_with_backlog(pcb, 1);
    if (!listen_pcb) {
        tcp_close(pcb);
        return false;
    }

    tcp_accept(listen_pcb, tcp_server_accept);
    return true;
}

void wireless_serial_init_rings(void)
{
    if (!rings_initialized) {
        spsc_ring_init(&rx_ring, rx_storage, CLI_RX_RING_SIZE);
        spsc_ring_init(&tx_ring, tx_storage, TELEMETRY_TX_RING_SIZE);
        rings_initialized = true;
    }
}

// -------------------------------------------------------------------------
// Core 0 Wi-Fi & I/O Bridge Implementation
// -------------------------------------------------------------------------
bool wireless_serial_init(void)
{
    wireless_serial_init_rings();

    client_connected = false;
    wifi_connected = false;

    // Initialize CYW43 Wi-Fi subsystem on Core 0 (Pico SDK requirement)
    if (cyw43_arch_init()) {
        printf("[Net] ERROR: cyw43_arch_init failed on Core 0!\n");
        return false;
    }

    cyw43_arch_enable_sta_mode();

    printf("[Net] Connecting to Wi-Fi SSID '%s'...\n", WIFI_SSID);
    int wifi_rc = cyw43_arch_wifi_connect_timeout_ms(
        WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_MIXED_PSK, 15000);
    if (wifi_rc) {
        wifi_rc = cyw43_arch_wifi_connect_timeout_ms(
            WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK, 10000);
    }

    if (wifi_rc == 0) {
        wifi_connected = true;
        const ip4_addr_t *ip = netif_ip4_addr(netif_list);
        if (ip) {
            snprintf(current_ip_str, sizeof(current_ip_str), "%s", ip4addr_ntoa(ip));
        }
        start_tcp_listener();
        printf("[Net] Connected! IP: %s, Wireless CLI port %d open.\n",
               current_ip_str, WIRELESS_SERIAL_PORT);
    } else {
        printf("[Net] WARNING: Initial Wi-Fi connection failed (%d). Will retry in background.\n", wifi_rc);
    }

    return true;
}

void wireless_serial_poll(void)
{
    cyw43_arch_poll();

    // 1. Maintain Wi-Fi Connection
    int link_status = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (link_status == CYW43_LINK_UP) {
        if (!wifi_connected) {
            wifi_connected = true;
            const ip4_addr_t *ip = netif_ip4_addr(netif_list);
            if (ip) {
                snprintf(current_ip_str, sizeof(current_ip_str), "%s", ip4addr_ntoa(ip));
            }
            start_tcp_listener();
            printf("[Net] Wi-Fi reconnected: %s\n", current_ip_str);
        }
    } else {
        wifi_connected = false;
        static uint32_t reconnect_counter = 0;
        reconnect_counter++;
        if (reconnect_counter >= 2500) { // ~5 seconds at 2 ms poll
            reconnect_counter = 0;
            cyw43_arch_wifi_connect_async(
                WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_MIXED_PSK);
        }
    }

    // 2. Drain Telemetry Ring Buffer (produced by Core 1) -> Fan out to TCP and USB CDC
    uint32_t avail = spsc_ring_available(&tx_ring);
    if (avail > 0) {
        uint8_t temp_buf[256];
        uint32_t to_read = (avail < sizeof(temp_buf)) ? avail : sizeof(temp_buf);

        if (client_connected && client_pcb != NULL) {
            u16_t sndbuf = tcp_sndbuf(client_pcb);
            if (sndbuf > 0 && to_read > sndbuf) {
                to_read = sndbuf;
            }
        }

        uint32_t bytes_read = spsc_ring_read(&tx_ring, temp_buf, to_read);
        if (bytes_read > 0) {
            // Mirror to USB CDC
            for (uint32_t i = 0; i < bytes_read; i++) {
                putchar(temp_buf[i]);
            }

            // Send to Wi-Fi TCP client
            if (client_connected && client_pcb != NULL) {
                err_t wr_err = tcp_write(client_pcb, temp_buf, bytes_read, TCP_WRITE_FLAG_COPY);
                if (wr_err == ERR_OK) {
                    tcp_output(client_pcb);
                }
            }
        }
    }

    // 3. Drain characters from USB CDC -> Push into rx_ring (for Core 1 CLI)
    int c = getchar_timeout_us(0);
    while (c != PICO_ERROR_TIMEOUT) {
        uint8_t ch = (uint8_t)c;
        spsc_ring_write(&rx_ring, &ch, 1);
        c = getchar_timeout_us(0);
    }
}

void wireless_serial_stop(void)
{
    if (client_pcb) close_client(client_pcb);
    if (listen_pcb) {
        tcp_close(listen_pcb);
        listen_pcb = NULL;
    }
    cyw43_arch_deinit();
}

size_t wireless_serial_write(const char *buf, size_t len)
{
    if (!buf || len == 0) return 0;
    if (!rings_initialized) {
        return fwrite(buf, 1, len, stdout);
    }
    return (size_t)spsc_ring_write(&tx_ring, (const uint8_t *)buf, (uint32_t)len);
}

size_t wireless_serial_write_str(const char *str)
{
    if (!str) return 0;
    return wireless_serial_write(str, strlen(str));
}

int wireless_serial_printf(const char *format, ...)
{
    char tmp[256];
    va_list args;
    va_start(args, format);
    int ret = vsnprintf(tmp, sizeof(tmp), format, args);
    va_end(args);

    if (ret > 0) {
        wireless_serial_write(tmp, (size_t)ret);
    }
    return ret;
}

size_t wireless_serial_read(char *buf, size_t max_len)
{
    if (!buf || max_len == 0) return 0;
    return (size_t)spsc_ring_read(&rx_ring, (uint8_t *)buf, (uint32_t)max_len);
}

int wireless_serial_getchar(void)
{
    uint8_t byte = 0;
    if (spsc_ring_read_byte(&rx_ring, &byte)) {
        return (int)byte;
    }
    return -1;
}

bool wireless_serial_is_connected(void)
{
    return client_connected;
}

bool wireless_serial_is_wifi_connected(void)
{
    return wifi_connected;
}

const char *wireless_serial_get_ip(void)
{
    return current_ip_str;
}

#endif // LIT5V_ENABLE_OTA && !PICO_RP2040
