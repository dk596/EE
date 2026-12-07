#!/usr/bin/env bash
set -e
source "$(dirname "$0")/secrets.py"


# 1. Set wireless regulatory country to US and ensure Wi-Fi radio is unblocked
raspi-config nonint do_wifi_country US
rfkill unblock wifi

# 2. Ensure no local DHCP server runs on RPi #2 so RPi #1 handles all leases
systemctl disable --now dnsmasq isc-dhcp-server 2>/dev/null || true

# 3. Remove any existing bridge, Ethernet, or AP profiles to prevent duplicates
for c in br0 br0-eth0 rpi-ap "Wired connection 1"; do
  nmcli con delete "$c" 2>/dev/null || true
done

# 4. Create Layer-2 bridge br0 with static IP 192.168.11.2/24 and RPi #1 as gateway
nmcli con add type bridge con-name br0 ifname br0 bridge.stp no \
  ipv4.method manual ipv4.addresses 192.168.11.2/24 \
  ipv4.gateway 192.168.11.1 ipv4.dns "1.1.1.1 8.8.8.8"

# 5. Attach eth0 as a Layer-2 bridge port without its own IPv4 address
nmcli con add type bridge-slave con-name br0-eth0 ifname eth0 master br0

# 6. Configure wlan0 as a WPA2 Access Point bridged directly into br0
nmcli con add type wifi con-name rpi-ap ifname wlan0 mode ap ssid "$AP_SSID" master br0 \
  wifi.band bg wifi.channel 6 \
  wifi-sec.key-mgmt wpa-psk wifi-sec.proto rsn \
  wifi-sec.pairwise ccmp wifi-sec.group ccmp wifi-sec.psk "$AP_PASS"

# 7. Activate the bridge and wireless access point (persists across reboots)
nmcli con up br0
nmcli con up br0-eth0
nmcli con up rpi-ap
