# LuCI application package: view, CSS, menu, ACL and the rpcd ucode plugin.
include $(TOPDIR)/rules.mk

# The directory is luci/ but the package keeps the standard LuCI app name.
LUCI_NAME:=luci-app-speedtest
PKG_NAME:=luci-app-speedtest

# Package metadata. PKGARCH is all because only JS and ucode are installed.
LUCI_TITLE:=LuCI support for the CAICT speed test
LUCI_DEPENDS:=+luci-base +rpcd-mod-ucode +speedtestd
LUCI_PKGARCH:=all

# luci.mk installs htdocs/root/po and emits the translation package.
include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature