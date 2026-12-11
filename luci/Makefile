include $(TOPDIR)/rules.mk

# The directory is luci/ but the package keeps the standard LuCI app name.
LUCI_NAME:=luci-app-speedtest
PKG_NAME:=luci-app-speedtest

LUCI_TITLE:=LuCI support for the CAICT speed test
LUCI_DEPENDS:=+luci-base +rpcd-mod-ucode +speedtestd
LUCI_PKGARCH:=all

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature