include $(TOPDIR)/rules.mk

PKG_NAME:=luci-app-temp
PKG_VERSION:=1.0.0
PKG_RELEASE:=1
PKG_LICENSE:=GPL-2.0-or-later

include $(INCLUDE_DIR)/package.mk

define Package/tempd
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=RAM-only thermal, hwmon, debugfs and system telemetry daemon
  DEPENDS:=
endef

define Package/tempd/conffiles
/etc/config/temp
endef

define Package/luci-app-temp
  SECTION:=luci
  CATEGORY:=LuCI
  SUBMENU:=3. Applications
  TITLE:=LuCI interface for thermal and hardware telemetry
  DEPENDS:=+tempd +rpcd +rpcd-mod-ucode +ucode-mod-socket +luci-base
  PKGARCH:=all
endef

define Build/Prepare
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) $(CURDIR)/../src/* $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CFLAGS) -std=c11 -O2 -flto=auto -Wall -Wextra -Werror \
		-ffunction-sections -fdata-sections \
		$(PKG_BUILD_DIR)/main.c \
		$(PKG_BUILD_DIR)/discover.c \
		$(PKG_BUILD_DIR)/ring.c \
		$(PKG_BUILD_DIR)/ipc.c \
		$(TARGET_LDFLAGS) -flto=auto -Wl,--gc-sections \
		-o $(PKG_BUILD_DIR)/tempd
endef

define Package/tempd/install
	$(INSTALL_DIR) $(1)/usr/sbin $(1)/etc/config $(1)/etc/init.d
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/tempd $(1)/usr/sbin/tempd
	$(INSTALL_CONF) $(CURDIR)/../root/etc/config/temp $(1)/etc/config/temp
	$(INSTALL_BIN) $(CURDIR)/../root/etc/init.d/tempd $(1)/etc/init.d/tempd
endef

define Package/luci-app-temp/install
	$(INSTALL_DIR) $(1)/usr/share/rpcd/ucode $(1)/usr/share/rpcd/acl.d $(1)/usr/share/luci/menu.d
	$(INSTALL_DIR) $(1)/www/luci-static/resources/view/status/temp $(1)/www/luci-static/resources/view/status/include
	$(INSTALL_DATA) $(CURDIR)/../root/usr/share/rpcd/ucode/luci.temp $(1)/usr/share/rpcd/ucode/luci.temp
	$(INSTALL_DATA) $(CURDIR)/../root/usr/share/rpcd/acl.d/luci-app-temp.json $(1)/usr/share/rpcd/acl.d/luci-app-temp.json
	$(INSTALL_DATA) $(CURDIR)/../root/usr/share/luci/menu.d/luci-app-temp.json $(1)/usr/share/luci/menu.d/luci-app-temp.json
	$(INSTALL_DATA) $(CURDIR)/../htdocs/luci-static/resources/view/status/temp/* $(1)/www/luci-static/resources/view/status/temp/
	$(INSTALL_DATA) $(CURDIR)/../htdocs/luci-static/resources/view/status/include/* $(1)/www/luci-static/resources/view/status/include/
endef

define Package/luci-app-temp/postinst
#!/bin/sh
[ -n "$${IPKG_INSTROOT}" ] && exit 0
rm -f /tmp/luci-indexcache* /tmp/luci-modulecache/* 2>/dev/null || true
/etc/init.d/rpcd reload 2>/dev/null || true
exit 0
endef

$(eval $(call BuildPackage,tempd))
$(eval $(call BuildPackage,luci-app-temp))
