#!/usr/bin/env bash
set -e
source "$(dirname "$0")/secrets.py"

# 1. Connect wlan0 to upstream Wi-Fi only if it doesn't already have an IPv4 address
if ! ip -4 -br addr show wlan0 | grep -q '/'; then
  nmcli con delete "$UPSTREAM_SSID" 2>/dev/null || true
  nmcli device wifi connect "$UPSTREAM_SSID" password "$UPSTREAM_PASS" ifname wlan0
fi

# 2. Configure static IP 192.168.11.1/24 on eth0 (no default gateway so WAN stays on wlan0)
nmcli con delete lan-eth0 2>/dev/null || true
nmcli con add type ethernet ifname eth0 con-name lan-eth0 ipv4.method manual ipv4.addresses 192.168.11.1/24
nmcli con up lan-eth0

# 3. Enable persistent IPv4 packet forwarding between eth0 and wlan0
echo "net.ipv4.ip_forward=1" > /etc/sysctl.d/99-ipforward.conf
sysctl -p /etc/sysctl.d/99-ipforward.conf

# 4. Configure nftables NAT masquerading so 192.168.11.0/24 shares wlan0's Internet connection
cat << 'EOF' > /etc/nftables.conf
#!/usr/sbin/nft -f
flush ruleset

table ip nat {
  chain postrouting {
    type nat hook postrouting priority srcnat;
    oifname "wlan0" masquerade
  }
}
EOF
systemctl enable --now nftables
nft -f /etc/nftables.conf

# 5. configure dnsmasq DHCP/DNS server strictly on eth0
cat << 'EOF' > /etc/dnsmasq.d/lan-dhcp.conf
interface=eth0
bind-interfaces
dhcp-range=192.168.11.100,192.168.11.199
dhcp-option=option:dns-server,1.1.1.1,8.8.8.8
EOF
systemctl enable dnsmasq && systemctl restart dnsmasq
