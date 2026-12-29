#!/usr/bin/env bash
# Installs virtax on this disposable host, puts the changed monitor in place, and runs the shop with and without a hold.
set -euo pipefail
trap 'echo "stopped at line $LINENO: $BASH_COMMAND"' ERR
cd "$(dirname "$0")/.."
version=0.1.26 releases=https://storage.googleapis.com/virtax-releases
group() { echo "::endgroup::"; echo "::group::$*"; }

echo "::group::host"
uname -r; nproc; free -m | sed -n 2p; ls -l /dev/kvm; grep -m1 'model name' /proc/cpuinfo
read -r card addr < <(ip -4 route get 1.1.1.1 | awk '{for(i=1;i<NF;i++){if($i=="dev")d=$(i+1);if($i=="src")s=$(i+1)}} END{if(d)print d,s}')

group "ssh to this host"
install -d -m 700 ~/.ssh
[ -f ~/.ssh/id_ed25519 ] || ssh-keygen -q -t ed25519 -N '' -f ~/.ssh/id_ed25519
cat ~/.ssh/id_ed25519.pub >> ~/.ssh/authorized_keys
chmod 600 ~/.ssh/authorized_keys; chmod go-w ~
sudo systemctl start ssh
ssh-keyscan -H "$addr" >> ~/.ssh/known_hosts 2>/dev/null
sudo sysctl -qw net.ipv4.conf.all.rp_filter=2
sudo iptables -I FORWARD -s 10.64.0.0/10 -j ACCEPT
sudo iptables -I FORWARD -d 10.64.0.0/10 -j ACCEPT

group "install virtax $version"
for f in SHA256SUMS virtax-install-linux-x86_64; do curl -fsSLO --retry 3 "$releases/releases/$version/$f"; done
grep ' virtax-install-linux-x86_64$' SHA256SUMS | sha256sum -c
chmod +x virtax-install-linux-x86_64
./virtax-install-linux-x86_64 init --example single-node
sed -i -E -e "s/^version = .*/version = \"$version\"/" -e "s/^ssh = .*/ssh = \"$USER@$addr\"/" \
    -e "s/^outside = .*/outside = \"$card\"/" -e "/^#/! s/192\.0\.2\.10/$addr/g" cluster.toml
./virtax-install-linux-x86_64 up cluster.toml
curl -fsSL "$releases/install-vx.sh" | VIRTAX_VERSION=$version sh
export PATH="$HOME/.local/bin:$PATH"
key=$(cat .virtax-state/api-key); echo "::add-mask::$key"
export VIRTAX_API=$addr VIRTAX_API_KEY=$key

group "the changed monitor"
sudo systemctl stop virtax-worker
sudo pkill virtax-vmm || true
sudo install -m 755 built/virtax-vmm /usr/local/bin/virtax-vmm
sudo systemctl start virtax-worker
for _ in $(seq 60); do vx node list | tee nodes.txt | grep -q 'worker.*alive' && break; sleep 1; done
cat nodes.txt

group "a machine of two processors"
gcc -O2 -static -no-pie -pthread -o shop guest/shop.c
at=$(nm shop | awk '$3=="after_check"{print $1}'); echo "after_check is at $at"
boot=$(vx disk from-image docker.io/library/busybox:1.37 --name boot --json | jq -r .id)
vx disk wait "$boot"
machine=$(vx machine create "$boot" --name shop --cpus 2 --memory 1G --json -- sleep 86400 | jq -r .id)
timeout 120 vx machine wait "$machine" running
vx machine fs write "$machine" /shop --input shop
vx machine exec "$machine" -- chmod 755 /shop
# Only a monitor whose machine runs listens, and this host has one machine.
pid=$(sudo cat /proc/net/unix | { grep -aoE 'vx-hold-[0-9]+' || true; } | sort -u | sed 's/vx-hold-//')
[ "$(wc -w <<<"$pid")" = 1 ] || { echo "FAIL: expected one monitor to listen, found: '$pid'"; pgrep -af virtax-vmm || true; exit 1; }
echo "the machine's monitor is process $pid"
ask() { python3 test/ask.py "$pid" "$@"; }
shop() { timeout 100 vx machine exec "$machine" -- /shop "$1"; }

echo "::endgroup::"
free1=$(shop 200000);            echo "no hold, before:  $free1"
ask arm 0 "$at" 1000 0
held=$(shop 2000);               counted=$(ask read)
echo "processor 0 held: $held | $counted"
ask off
free2=$(shop 200000);            echo "no hold, after:   $free2"
vx machine exec "$machine" -- uptime
{ echo "| Run | Result |"; echo "| - | - |"; echo "| No hold, before | $free1 |"; echo "| Processor 0 held 1 ms | $held, $counted |"
  echo "| No hold, after | $free2 |"; } >> "${GITHUB_STEP_SUMMARY:-/dev/null}"
twice=$(sed -E 's/.*sold_twice=([0-9]+).*/\1/' <<<"$held"); stops=$(sed -E 's/stops=([0-9]+).*/\1/' <<<"$counted")
if [ "$twice" -ge 1900 ] && [ "$stops" -ge 1900 ]; then echo "PASS"; else echo "FAIL"; exit 1; fi
