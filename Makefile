# Makefile for LIT-5V
# Builds target executables for Raspberry Pi Pico (RP2040), Pico 2 (RP2350),
# and Pico 2 W (RP2350 with on-demand Wi-Fi A/B OTA updater).

.PHONY: all pico1 pico2 pico2_w clean

all: pico1 pico2 pico2_w

pico1: build_pico1/CMakeCache.txt
	cmake --build build_pico1 -j$$(nproc 2>/dev/null || echo 4)

pico2: build_pico2/CMakeCache.txt
	cmake --build build_pico2 -j$$(nproc 2>/dev/null || echo 4)

LIT5V_ALLOW_NETWORK_OTA ?=

pico2_w: build_pico2_w/CMakeCache.txt
	@RECONF=0; \
	if [ -f .env.ota ] && [ .env.ota -nt build_pico2_w/CMakeCache.txt ]; then RECONF=1; fi; \
	if [ ! -f build_pico2_w/src/generated/net_secrets.h ]; then RECONF=1; fi; \
	if ! grep -q '^MQTT_HOST:' build_pico2_w/CMakeCache.txt; then RECONF=1; fi; \
	if [ -n "$(LIT5V_ALLOW_NETWORK_OTA)" ]; then \
		CACHED=$$(grep -m1 '^LIT5V_ALLOW_NETWORK_OTA:BOOL=' build_pico2_w/CMakeCache.txt | cut -d= -f2); \
		if [ "$$CACHED" != "$(LIT5V_ALLOW_NETWORK_OTA)" ]; then RECONF=1; fi; \
	fi; \
	if [ "$$RECONF" = "1" ]; then \
		if [ -f .env.ota ]; then set -a; . ./.env.ota; set +a; fi; \
		NET_OTA="$${LIT5V_ALLOW_NETWORK_OTA:-ON}"; \
		if [ -n "$(LIT5V_ALLOW_NETWORK_OTA)" ]; then NET_OTA="$(LIT5V_ALLOW_NETWORK_OTA)"; fi; \
		rm -f build_pico2_w/src/CMakeFiles/lit5v_core.dir/ota_updater.c.o \
		      build_pico2_w/src/CMakeFiles/lit5v_core.dir/ha_mqtt.c.o \
		      build_pico2_w/src/CMakeFiles/lit5v.dir/lit5v.c.o; \
		cmake -B build_pico2_w -DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release \
			-DLIT5V_ENABLE_OTA=ON \
			-DLIT5V_ALLOW_NETWORK_OTA="$$NET_OTA" \
			-DWIFI_SSID="$${WIFI_SSID}" -DWIFI_PASSWORD="$${WIFI_PASSWORD}" \
			-DMQTT_HOST="$${MQTT_HOST}" -DMQTT_PORT="$${MQTT_PORT:-1883}" \
			-DMQTT_USER="$${MQTT_USER}" -DMQTT_PASSWORD="$${MQTT_PASSWORD}"; \
	fi
	cmake --build build_pico2_w -j$$(nproc 2>/dev/null || echo 4)
	picotool partition create partition_table.json build_pico2_w/pt.uf2

build_pico1/CMakeCache.txt:
	cmake -B build_pico1 -DPICO_BOARD=pico -DCMAKE_BUILD_TYPE=Release

build_pico2/CMakeCache.txt:
	cmake -B build_pico2 -DPICO_BOARD=pico2 -DCMAKE_BUILD_TYPE=Release

build_pico2_w/CMakeCache.txt:
	@if [ -f .env.ota ]; then set -a; . ./.env.ota; set +a; fi; \
	NET_OTA="$${LIT5V_ALLOW_NETWORK_OTA:-ON}"; \
	if [ -n "$(LIT5V_ALLOW_NETWORK_OTA)" ]; then NET_OTA="$(LIT5V_ALLOW_NETWORK_OTA)"; fi; \
	cmake -B build_pico2_w -DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release \
		-DLIT5V_ENABLE_OTA=ON \
		-DLIT5V_ALLOW_NETWORK_OTA="$$NET_OTA" \
		-DWIFI_SSID="$${WIFI_SSID}" -DWIFI_PASSWORD="$${WIFI_PASSWORD}" \
		-DMQTT_HOST="$${MQTT_HOST}" -DMQTT_PORT="$${MQTT_PORT:-1883}" \
		-DMQTT_USER="$${MQTT_USER}" -DMQTT_PASSWORD="$${MQTT_PASSWORD}"

clean:
	rm -rf build_pico1 build_pico2 build_pico2_w
