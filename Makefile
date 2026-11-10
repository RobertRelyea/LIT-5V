# Makefile for LIT-5V
# Builds target executables for Raspberry Pi Pico (RP2040), Pico 2 (RP2350),
# and Pico 2 W (RP2350 with on-demand Wi-Fi A/B OTA updater).

.PHONY: all pico1 pico2 pico2_w clean

all: pico1 pico2 pico2_w

pico1: build_pico1/CMakeCache.txt
	cmake --build build_pico1 -j$$(nproc 2>/dev/null || echo 4)

pico2: build_pico2/CMakeCache.txt
	cmake --build build_pico2 -j$$(nproc 2>/dev/null || echo 4)

pico2_w: build_pico2_w/CMakeCache.txt
	@if [ -f .env.ota ] && [ .env.ota -nt build_pico2_w/CMakeCache.txt ]; then \
		set -a; . ./.env.ota; set +a; \
		rm -f build_pico2_w/src/CMakeFiles/lit5v_core.dir/ota_updater.c.o; \
		cmake -B build_pico2_w -DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release \
			-DLIT5V_ENABLE_OTA=ON -DWIFI_SSID="$${WIFI_SSID}" -DWIFI_PASSWORD="$${WIFI_PASSWORD}"; \
	fi
	cmake --build build_pico2_w -j$$(nproc 2>/dev/null || echo 4)
	picotool partition create partition_table.json build_pico2_w/pt.uf2

build_pico1/CMakeCache.txt:
	cmake -B build_pico1 -DPICO_BOARD=pico -DCMAKE_BUILD_TYPE=Release

build_pico2/CMakeCache.txt:
	cmake -B build_pico2 -DPICO_BOARD=pico2 -DCMAKE_BUILD_TYPE=Release

build_pico2_w/CMakeCache.txt:
	@if [ -f .env.ota ]; then set -a; . ./.env.ota; set +a; fi; \
	cmake -B build_pico2_w -DPICO_BOARD=pico2_w -DCMAKE_BUILD_TYPE=Release \
		-DLIT5V_ENABLE_OTA=ON -DWIFI_SSID="$${WIFI_SSID}" -DWIFI_PASSWORD="$${WIFI_PASSWORD}"

clean:
	rm -rf build_pico1 build_pico2 build_pico2_w
