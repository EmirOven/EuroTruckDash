CC       := gcc
PKG_CONFIG := pkg-config
CFLAGS   := -Wall -Wextra -O2 -std=c11 $(shell $(PKG_CONFIG) --cflags sdl3)
LDFLAGS  := $(shell $(PKG_CONFIG) --libs sdl3) -lm

TARGET   := eurotruck-dash
SRCS     := src/main.c src/hid_gamepad.c src/fbdev_backend.c src/button_config.c src/telemetry.c src/map_view.c src/bt_hid.c src/ui_widgets.c
OBJS     := $(SRCS:.c=.o)

.PHONY: all clean sync dev companion

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

src/%.o: src/%.c src/hid_gamepad.h src/fbdev_backend.h src/button_config.h src/telemetry.h src/map_view.h src/bt_hid.h src/ui_widgets.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)

sync:
	ssh wave2 'mkdir -p ~/EuroTruckDash/src ~/EuroTruckDash/scripts ~/EuroTruckDash/config/icons'
	scp Makefile README.md wave2:~/EuroTruckDash/
	scp src/main.c src/hid_gamepad.c src/hid_gamepad.h src/fbdev_backend.c src/fbdev_backend.h src/button_config.c src/button_config.h src/telemetry.c src/telemetry.h src/map_view.c src/map_view.h src/bt_hid.c src/bt_hid.h src/ui_widgets.c src/ui_widgets.h wave2:~/EuroTruckDash/src/
	scp scripts/setup_usb_gadget.sh scripts/run_wave2.sh scripts/bt_hid_server.py wave2:~/EuroTruckDash/scripts/
	@if [ -f config/buttons.conf ]; then scp -r config/buttons.conf config/icons wave2:~/EuroTruckDash/config/; fi
	ssh wave2 'chmod +x ~/EuroTruckDash/scripts/*.sh'

companion:
	python3 companion/app.py

dev: sync
	ssh wave2 'cd ~/EuroTruckDash && make'
	ssh -t wave2 'cd ~/EuroTruckDash && ./scripts/run_wave2.sh'
