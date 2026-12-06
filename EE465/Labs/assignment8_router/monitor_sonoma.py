#!/usr/bin/env python3
import subprocess
from collections import defaultdict
from datetime import datetime

# Build the tshark capture command:
# -i eth0: listen on Ethernet interface eth0
# -l: flush stdout after every packet for real-time output
# -n: skip DNS/MAC name resolution for speed
# -B 2: keep a small 2 MB kernel ring buffer so packets aren't queued in large batches on Pi 3
# -f "not port 22": drop SSH traffic in-kernel so your own terminal session doesn't flood tshark
# -T fields / -e ...: output tab-separated source MAC, source IP, and HTTP Host
cmd = [
    "tshark", "-i", "eth0", "-l", "-n", "-B", "2",
    "-f", "not port 22",
    "-T", "fields", "-E", "separator=\t",
    "-e", "eth.src", "-e", "ip.src", "-e", "http.host"
]

# Track total Ethernet frames seen per client MAC address and total HTTP matches
mac_frames = defaultdict(int)
http_count = 0

# Start tshark in the background with line-buffered pipe reading (bufsize=1) so lines arrive immediately
proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True, bufsize=1)

# Open the log file in append mode so existing entries are preserved across runs
with open("sonoma_http_requests.log", "a") as log:
    for line in proc.stdout:
        # Split each tab-separated line into MAC, IP, and HTTP Host (pad missing columns with "")
        src_mac, src_ip, host = (line.rstrip("\n").split("\t") + ["", "", ""])[:3]
        # Strip optional :port (e.g., ":80") and convert to lowercase
        host = host.split(":")[0].lower()

        # Increment total Ethernet frame count for this client's MAC address (counts all frames, not just HTTP)
        if src_mac:
            mac_frames[src_mac] += 1

        # Trigger only on unencrypted HTTP requests targeting sonoma.edu or any subdomain (e.g., www.sonoma.edu)
        if host == "sonoma.edu" or host.endswith(".sonoma.edu"):
            http_count += 1
            now = datetime.now().strftime("%Y-%m-%d %H:%M:%S")

            # Print color-coded alert to the terminal using ANSI escape codes (flush=True avoids stdout buffering)
            print(
                f"\033[96m[{now}]\033[0m "
                f"IP: \033[93m{src_ip}\033[0m | "
                f"MAC: \033[95m{src_mac}\033[0m | "
                f"Domain: \033[94m{host}\033[0m | "
                f"HTTP#: \033[92m{http_count}\033[0m | "
                f"MAC Frames: \033[93m{mac_frames[src_mac]}\033[0m",
                flush=True
            )

            # Write plain-text record to the log file and flush immediately to disk
            log.write(f"[{now}] IP={src_ip} | MAC={src_mac} | Domain={host} | HTTP#={http_count} | MAC_Frames={mac_frames[src_mac]}\n")
            log.flush()
