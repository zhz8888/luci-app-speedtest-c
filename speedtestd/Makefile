# OpenWrt package for the C daemon: one binary, procd script and UCI defaults.
include $(TOPDIR)/rules.mk

# Package metadata. PKG_NAME matches the installed binary and init service.
PKG_NAME:=speedtestd
PKG_VERSION:=0.1.0
PKG_RELEASE:=1
PKG_LICENSE:=MIT
PKG_MAINTAINER:=XiaoMengXinX

PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

define Package/speedtestd
  SECTION:=net
  CATEGORY:=Network
  TITLE:=CAICT (global speed test) backend
  URL:=https://github.com/XiaoMengXinX/globalspeedtest-go
  DEPENDS:=+libmbedtls +ca-bundle
endef

define Package/speedtestd/description
  C11 rewrite of the CAICT measurement backend. It discovers nodes through
  the CAICT control plane, issues a node session, measures latency, download
  and confirmed upload, and writes a state file consumed by luci-app-speedtest.
endef

# Build from the in-tree sources; there is no download step.
define Build/Prepare
	rm -rf $(PKG_BUILD_DIR)
	mkdir -p $(PKG_BUILD_DIR)
	$(CP) ./src/* $(PKG_BUILD_DIR)/
endef

# Size, hardening and dead-code elimination flags for the target.
TARGET_CFLAGS += -Os -ffunction-sections -fdata-sections \
	-fstack-protector-strong -D_FORTIFY_SOURCE=2 \
	-fno-unwind-tables -fno-asynchronous-unwind-tables
TARGET_LDFLAGS += -Wl,--gc-sections -s

# Compile every C source into one dynamically linked binary.
define Build/Compile
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) -DHAVE_MBEDTLS \
		-o $(PKG_BUILD_DIR)/speedtestd \
		$(PKG_BUILD_DIR)/*.c \
		$(TARGET_LDFLAGS) -lmbedtls -lmbedx509 -lmbedcrypto -lpthread -lm
endef

# Install the daemon, procd script and UCI defaults.
define Package/speedtestd/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/speedtestd $(1)/usr/bin/speedtestd
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/speedtest.init $(1)/etc/init.d/speedtest
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/speedtest.config $(1)/etc/config/speedtest
endef

$(eval $(call BuildPackage,speedtestd))