CC ?= gcc
PKG_CONFIG ?= pkg-config
PREFIX ?= $(HOME)/.local
BINDIR ?= $(PREFIX)/bin
DMS_PLUGIN_DIR ?= $(HOME)/.config/dms/plugins/surfaceOSK

PKGS = gtk4 gtk4-layer-shell-0 cairo pangocairo gio-2.0
CFLAGS ?= -O2 -Wall -Wextra -std=gnu11
CFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDFLAGS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

TARGET = surface-osk

all: $(TARGET)

$(TARGET): src/surface-osk.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

install: $(TARGET)
	install -d $(BINDIR)
	install -m 755 $(TARGET) $(BINDIR)/$(TARGET)

install-desktop:
	install -d $(PREFIX)/share/applications
	install -m 644 packaging/surface-osk.desktop $(PREFIX)/share/applications/surface-osk.desktop

install-dms:
	install -d $(DMS_PLUGIN_DIR)
	install -m 644 dms-plugin/plugin.json $(DMS_PLUGIN_DIR)/plugin.json
	install -m 644 dms-plugin/SurfaceOSKWidget.qml $(DMS_PLUGIN_DIR)/SurfaceOSKWidget.qml
	install -m 644 dms-plugin/SurfaceOSKSettings.qml $(DMS_PLUGIN_DIR)/SurfaceOSKSettings.qml

uninstall:
	rm -f $(BINDIR)/$(TARGET)
	rm -f $(PREFIX)/share/applications/surface-osk.desktop
	rm -rf $(DMS_PLUGIN_DIR)

clean:
	rm -f $(TARGET)

.PHONY: all install install-desktop install-dms uninstall clean
