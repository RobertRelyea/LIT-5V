#include "ota_updater.h"
#include "lit5v_gpio.h"
#include "button_events.h"
#include "platter_control.h"
#include "pico/stdlib.h"
#include <stdio.h>
#include <string.h>

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040

#include "net_secrets.h"
#include "pico/bootrom.h"
#include "boot/picobin.h"
#include "boot/picoboot.h"
#include "boot/uf2.h"
#include "hardware/flash.h"
#include "hardware/watchdog.h"
#include "pico/cyw43_arch.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/netif.h"

#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif

#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
#endif

// 4 KB aligned scratch workarea required by RP2350 bootrom partition & buy APIs
static uint8_t __attribute__((aligned(4096))) bootrom_workarea[4096];

// Bitmask tracking which 4 KB sectors of the target partition have been erased
// 64 bytes = 512 bits = 512 * 4 KB = 2048 KB max partition size
static uint8_t erased_sectors[64];

typedef struct {
    uint32_t part_start_offset;
    uint32_t part_size;
    uint32_t blocks_written;
    uint32_t total_blocks;
    volatile bool client_connected;
    volatile bool transfer_complete;
    volatile bool transfer_error;
    uint8_t  rx_buf[512];
    size_t   rx_len;
} ota_session_t;

static ota_session_t ota_session;
static struct tcp_pcb *ota_listen_pcb = NULL;
static struct tcp_pcb *ota_client_pcb = NULL;

void ota_confirm_boot_image(void)
{
    boot_info_t info;
    if (rom_get_boot_info(&info)) {
        printf("[OTA] Boot Info: type=%u, partition=%d, flags=0x%02x\n",
               info.boot_type, info.partition, info.tbyb_and_update_info);
    }
    // Always call rom_explicit_buy to commit new image and disarm TBYB watchdog
    int rc = rom_explicit_buy(bootrom_workarea, sizeof(bootrom_workarea));
    if (rc == BOOTROM_OK) {
        printf("[OTA] Explicitly confirmed (bought) new firmware image.\n");
    } else {
        printf("[OTA] rom_explicit_buy returned %d\n", rc);
    }
}

static bool flash_uf2_block(const struct uf2_block *blk)
{
    if (blk->magic_start0 != UF2_MAGIC_START0 ||
        blk->magic_start1 != UF2_MAGIC_START1 ||
        blk->magic_end != UF2_MAGIC_END) {
        printf("[OTA] ERROR: Invalid UF2 block magic numbers!\n");
        return false;
    }

    // Ignore non-main-flash metadata blocks (e.g. picotool RP2 ignore block)
    if ((blk->flags & UF2_FLAG_NOT_MAIN_FLASH) || blk->payload_size == 0) {
        return true;
    }

    if ((blk->flags & UF2_FLAG_FAMILY_ID_PRESENT) &&
        blk->file_size != RP2350_ARM_S_FAMILY_ID) {
        // Ignore blocks targeted at other UF2 families or absolute metadata tags
        return true;
    }

    if (blk->target_addr < XIP_BASE) {
        printf("[OTA] ERROR: UF2 target_addr 0x%08lx below XIP_BASE\n",
               (unsigned long)blk->target_addr);
        return false;
    }

    // Calculate offset within the partition
    uint32_t image_offset = blk->target_addr - XIP_BASE;
    if (image_offset >= ota_session.part_start_offset &&
        image_offset < ota_session.part_start_offset + ota_session.part_size &&
        ota_session.part_start_offset >= 0x100000u) {
        // Handle pre-relocated UF2 addresses if ever used
        image_offset -= ota_session.part_start_offset;
    }

    if (image_offset + FLASH_PAGE_SIZE > ota_session.part_size) {
        // Skip blocks outside partition bounds (e.g. metadata tags or other partitions)
        return true;
    }

    if ((image_offset & (FLASH_PAGE_SIZE - 1)) != 0) {
        printf("[OTA] ERROR: UF2 target_addr 0x%08lx not 256-byte page aligned\n",
               (unsigned long)blk->target_addr);
        return false;
    }

    uint32_t sector_idx = image_offset / FLASH_SECTOR_SIZE;
    if (sector_idx >= sizeof(erased_sectors) * 8) {
        printf("[OTA] ERROR: Sector index %lu out of range\n", (unsigned long)sector_idx);
        return false;
    }

    // Erase the 4 KB sector on first touch
    if (!(erased_sectors[sector_idx >> 3] & (1u << (sector_idx & 7)))) {
        uintptr_t sector_storage_addr =
            (uintptr_t)XIP_BASE + ota_session.part_start_offset + (sector_idx * FLASH_SECTOR_SIZE);
        cflash_flags_t erase_flags = {
            .flags = (CFLASH_OP_VALUE_ERASE << CFLASH_OP_LSB) |
                     (CFLASH_SECLEVEL_VALUE_SECURE << CFLASH_SECLEVEL_LSB) |
                     (CFLASH_ASPACE_VALUE_STORAGE << CFLASH_ASPACE_LSB)
        };
        int rc = rom_flash_op(erase_flags, sector_storage_addr, FLASH_SECTOR_SIZE, NULL);
        if (rc != BOOTROM_OK) {
            printf("[OTA] ERROR: rom_flash_op erase failed at 0x%08lx (rc=%d)\n",
                   (unsigned long)sector_storage_addr, rc);
            return false;
        }
        erased_sectors[sector_idx >> 3] |= (1u << (sector_idx & 7));
    }

    // Program the 256-byte flash page
    uintptr_t page_storage_addr =
        (uintptr_t)XIP_BASE + ota_session.part_start_offset + image_offset;
    cflash_flags_t prog_flags = {
        .flags = (CFLASH_OP_VALUE_PROGRAM << CFLASH_OP_LSB) |
                 (CFLASH_SECLEVEL_VALUE_SECURE << CFLASH_SECLEVEL_LSB) |
                 (CFLASH_ASPACE_VALUE_STORAGE << CFLASH_ASPACE_LSB)
    };
    int rc = rom_flash_op(prog_flags, page_storage_addr, FLASH_PAGE_SIZE, (uint8_t *)blk->data);
    if (rc != BOOTROM_OK) {
        printf("[OTA] ERROR: rom_flash_op program failed at 0x%08lx (rc=%d)\n",
               (unsigned long)page_storage_addr, rc);
        return false;
    }

    ota_session.blocks_written++;
    ota_session.total_blocks = blk->num_blocks;
    if ((ota_session.blocks_written % 64) == 0 || ota_session.blocks_written == blk->num_blocks) {
        printf("[OTA] Flashed %lu / %lu blocks...\n",
               (unsigned long)ota_session.blocks_written,
               (unsigned long)blk->num_blocks);
    }

    return true;
}

static void ota_close_client(struct tcp_pcb *tpcb)
{
    if (!tpcb) return;
    tcp_arg(tpcb, NULL);
    tcp_recv(tpcb, NULL);
    tcp_err(tpcb, NULL);
    tcp_close(tpcb);
    if (tpcb == ota_client_pcb) {
        ota_client_pcb = NULL;
    }
    ota_session.client_connected = false;
}

static void ota_tcp_err(void *arg, err_t err)
{
    (void)arg;
    printf("[OTA] TCP connection error/reset (err=%d)\n", (int)err);
    ota_client_pcb = NULL;
    ota_session.client_connected = false;
}

static err_t ota_tcp_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (!p) {
        printf("[OTA] Client closed connection.\n");
        ota_close_client(tpcb);
        return ERR_OK;
    }

    if (err != ERR_OK) {
        pbuf_free(p);
        return err;
    }

    struct pbuf *cur = p;
    while (cur != NULL) {
        const uint8_t *payload = (const uint8_t *)cur->payload;
        size_t rem = cur->len;

        while (rem > 0) {
            size_t space = sizeof(ota_session.rx_buf) - ota_session.rx_len;
            size_t copy_len = (rem < space) ? rem : space;
            memcpy(&ota_session.rx_buf[ota_session.rx_len], payload, copy_len);
            ota_session.rx_len += copy_len;
            payload += copy_len;
            rem -= copy_len;

            // Check for 4-byte "DONE" command at start of frame
            if (ota_session.rx_len == 4 && memcmp(ota_session.rx_buf, "DONE", 4) == 0) {
                ota_session.rx_len = 0;
                const char *ack = "BOOT\n";
                tcp_write(tpcb, ack, strlen(ack), TCP_WRITE_FLAG_COPY);
                tcp_output(tpcb);
                ota_session.transfer_complete = true;
                break;
            }

            // Process full 512-byte UF2 block
            if (ota_session.rx_len == sizeof(struct uf2_block)) {
                struct uf2_block blk;
                memcpy(&blk, ota_session.rx_buf, sizeof(blk));
                ota_session.rx_len = 0;

                if (flash_uf2_block(&blk)) {
                    const char *ack = "OK\n";
                    tcp_write(tpcb, ack, strlen(ack), TCP_WRITE_FLAG_COPY);
                    tcp_output(tpcb);
                } else {
                    const char *nak = "ERR\n";
                    tcp_write(tpcb, nak, strlen(nak), TCP_WRITE_FLAG_COPY);
                    tcp_output(tpcb);
                    ota_session.transfer_error = true;
                    break;
                }
            }
        }
        cur = cur->next;
    }

    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t ota_tcp_accept(void *arg, struct tcp_pcb *newpcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || !newpcb) {
        return ERR_VAL;
    }

    if (ota_client_pcb != NULL) {
        printf("[OTA] Rejecting concurrent connection.\n");
        tcp_abort(newpcb);
        return ERR_ABRT;
    }

    printf("[OTA] Client connected! Starting UF2 stream...\n");
    ota_client_pcb = newpcb;
    ota_session.client_connected = true;
    ota_session.blocks_written = 0;
    ota_session.total_blocks = 0;
    ota_session.transfer_complete = false;
    ota_session.transfer_error = false;
    ota_session.rx_len = 0;
    memset(erased_sectors, 0, sizeof(erased_sectors));

    tcp_arg(newpcb, NULL);
    tcp_recv(newpcb, ota_tcp_recv);
    tcp_err(newpcb, ota_tcp_err);
    return ERR_OK;
}

bool ota_run_server(void)
{
    printf("\n=========================================\n");
    printf("  Entering Wi-Fi OTA Firmware Update Mode\n");
    printf("=========================================\n");

    // 1. Ensure all turntable motors are safely stopped
    set_tonearm_transport_dc(0, true);
    set_tonearm_lift_dc(0, true);
    platter_control_enable(false);

    if (strlen(WIFI_SSID) == 0) {
        printf("[OTA] ERROR: WIFI_SSID is empty! Configure .env.ota and rebuild.\n");
        return false;
    }

    // 2. Query RP2350 bootrom for the inactive A/B target partition
    boot_info_t binfo;
    int current_part = 0;
    if (rom_get_boot_info(&binfo) && binfo.partition >= 0) {
        current_part = binfo.partition;
    }

    int pt_rc = rom_load_partition_table(bootrom_workarea, sizeof(bootrom_workarea), false);
    if (pt_rc != BOOTROM_OK) {
        printf("[OTA] ERROR: rom_load_partition_table failed (rc=%d).\n", pt_rc);
        return false;
    }

    // Invert active partition: if running partition 0 (A), target 1 (B); if running 1 (B), target 0 (A)
    int target_part_num = (current_part == 0) ? 1 : 0;
    int b_part = rom_get_b_partition(0);
    if (b_part >= 0 && current_part == 0) {
        target_part_num = b_part;
    }

    // Partition 0 (Main A): 0x00002000 (1984 KB)
    // Partition 1 (Main B): 0x001f2000 (1984 KB)
    uint32_t target_offset = (target_part_num == 0) ? 0x00002000u : 0x001f2000u;
    uint32_t target_size   = 1984u * 1024u;

    memset(&ota_session, 0, sizeof(ota_session));
    ota_session.part_start_offset = target_offset;
    ota_session.part_size = target_size;

    printf("[OTA] Booted from partition #%d -> Inactive target partition #%d: offset 0x%06lx (%lu KB)\n",
           current_part,
           target_part_num,
           (unsigned long)ota_session.part_start_offset,
           (unsigned long)(ota_session.part_size / 1024));

    // 3. Connect to Wi-Fi only if not already connected
    bool we_initialized_wifi = false;
    const ip4_addr_t *ip = (netif_list != NULL) ? netif_ip4_addr(netif_list) : NULL;
    if (!ip || !cyw43_is_initialized(&cyw43_state)) {
        if (cyw43_arch_init()) {
            printf("[OTA] ERROR: cyw43_arch_init() failed!\n");
            return false;
        }
        we_initialized_wifi = true;
        cyw43_arch_enable_sta_mode();
        printf("[OTA] Connecting to Wi-Fi SSID '%s'...\n", WIFI_SSID);

        int wifi_rc = cyw43_arch_wifi_connect_timeout_ms(
            WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_MIXED_PSK, 20000);
        if (wifi_rc) {
            printf("[OTA] Mixed PSK connect returned %d (link=%d). Retrying with WPA2 AES...\n",
                   wifi_rc, cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA));
            wifi_rc = cyw43_arch_wifi_connect_timeout_ms(
                WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK, 15000);
        }

        if (wifi_rc) {
            printf("[OTA] ERROR: Wi-Fi connection timed out or failed (rc=%d, link=%d)!\n",
                   wifi_rc, cyw43_wifi_link_status(&cyw43_state, CYW43_ITF_STA));
            printf("[OTA] Note: Pico 2 W only supports 2.4 GHz 802.11b/g/n networks.\n");
            cyw43_arch_deinit();
            return false;
        }
        ip = netif_ip4_addr(netif_list);
    }
    printf("[OTA] Connected! IP Address: %s\n", ip ? ip4addr_ntoa(ip) : "unknown");

    // 4. Start raw lwIP TCP server on port 4242
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb) {
        printf("[OTA] ERROR: tcp_new_ip_type() failed!\n");
        if (we_initialized_wifi) cyw43_arch_deinit();
        return false;
    }

    err_t bind_err = tcp_bind(pcb, IP_ANY_TYPE, OTA_TCP_PORT);
    if (bind_err != ERR_OK) {
        printf("[OTA] ERROR: tcp_bind(%d) failed (err=%d)!\n", OTA_TCP_PORT, (int)bind_err);
        tcp_close(pcb);
        if (we_initialized_wifi) cyw43_arch_deinit();
        return false;
    }

    ota_listen_pcb = tcp_listen_with_backlog(pcb, 1);
    if (!ota_listen_pcb) {
        printf("[OTA] ERROR: tcp_listen() failed!\n");
        tcp_close(pcb);
        if (we_initialized_wifi) cyw43_arch_deinit();
        return false;
    }
    tcp_accept(ota_listen_pcb, ota_tcp_accept);

    printf("[OTA] Listening on %s:%d\n", ip ? ip4addr_ntoa(ip) : "0.0.0.0", OTA_TCP_PORT);
    printf("[OTA] Run on host: python3 tools/ota_upload.py %s build_pico2_w/src/lit5v.uf2\n",
           ip ? ip4addr_ntoa(ip) : "<ip>");
    printf("[OTA] Press STOP button (when not actively flashing) or 'q' in serial to abort.\n");

    // Wait until STOP button is released if user held it to enter OTA mode
    while (is_stop_button_down()) {
        cyw43_arch_poll();
        button_events_poll(10);
        sleep_ms(10);
    }

    uint32_t led_timer_ms = 0;
    bool led_state = false;
    bool aborted = false;

    while (!ota_session.transfer_complete) {
        cyw43_arch_poll();
        button_events_poll(5);

        // Blink onboard Wi-Fi LED to indicate OTA server is active
        led_timer_ms += 5;
        uint32_t blink_period = ota_session.client_connected ? 100 : 400;
        if (led_timer_ms >= blink_period) {
            led_timer_ms = 0;
            led_state = !led_state;
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, led_state);
        }

        // Allow aborting before a flash transfer starts
        if (!ota_session.client_connected && ota_session.blocks_written == 0) {
            if (is_stop_button_down()) {
                printf("[OTA] STOP button pressed. Aborting OTA mode...\n");
                aborted = true;
                break;
            }
            int c = getchar_timeout_us(0);
            if (c == 'q' || c == 'Q') {
                printf("[OTA] Serial abort requested. Exiting OTA mode...\n");
                aborted = true;
                break;
            }
        }

        if (ota_session.transfer_error) {
            printf("[OTA] Transfer failed. Closing client connection.\n");
            if (ota_client_pcb) {
                ota_close_client(ota_client_pcb);
            }
            ota_session.transfer_error = false;
        }

        sleep_ms(5);
    }

    // Drain any queued button events generated while in OTA mode
    tt_event_t dummy_evt;
    while (button_events_pop(&dummy_evt)) {}

    if (aborted) {
        if (ota_client_pcb) ota_close_client(ota_client_pcb);
        if (ota_listen_pcb) {
            tcp_close(ota_listen_pcb);
            ota_listen_pcb = NULL;
        }
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, false);
        if (we_initialized_wifi) {
            cyw43_arch_deinit();
        }
        printf("[OTA] Returning to normal turntable operation.\n\n");
        return false;
    }

    printf("[OTA] Firmware upload complete (%lu blocks)! Rebooting into new partition...\n",
           (unsigned long)ota_session.blocks_written);

    // Allow final TCP ACK ("BOOT\n") to transmit before tearing down Wi-Fi
    for (int i = 0; i < 20; i++) {
        cyw43_arch_poll();
        sleep_ms(10);
    }

    if (ota_client_pcb) ota_close_client(ota_client_pcb);
    if (ota_listen_pcb) {
        tcp_close(ota_listen_pcb);
        ota_listen_pcb = NULL;
    }
    cyw43_arch_deinit();

    uint32_t update_base = (uint32_t)XIP_BASE + ota_session.part_start_offset;
    printf("[OTA] Triggering bootrom reboot into new partition (0x%08lx)...\n",
           (unsigned long)update_base);
    stdio_flush();
    sleep_ms(100);
    int rb_rc = rom_reboot(
        REBOOT2_FLAG_REBOOT_TYPE_FLASH_UPDATE | REBOOT2_FLAG_NO_RETURN_ON_SUCCESS,
        100,
        update_base,
        0);
    printf("[OTA] ERROR: rom_reboot returned %d, falling back to watchdog_reboot!\n", rb_rc);
    watchdog_reboot(0, 0, 10);
    while (1) {
        tight_loop_contents();
    }
    return true;
}

static volatile bool g_ota_requested = false;

void ota_request_server(void)
{
    g_ota_requested = true;
}

bool ota_is_requested(void)
{
    bool req = g_ota_requested;
    g_ota_requested = false;
    return req;
}

#else // !defined(LIT5V_ENABLE_OTA) || PICO_RP2040

void ota_confirm_boot_image(void)
{
    // No-op on non-OTA builds
}

bool ota_run_server(void)
{
    printf("[OTA] Over-The-Air update is not enabled in this build (requires 'pico2_w' target).\n");
    return false;
}

void ota_request_server(void)
{
}

bool ota_is_requested(void)
{
    return false;
}

#endif
