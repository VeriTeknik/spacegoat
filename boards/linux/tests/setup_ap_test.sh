#!/bin/bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# The root half of the setup network (deploy/setup-ap), tried with stand-ins for the tools it calls.
# Run as root in a throwaway container: it puts the stand-ins at /usr/sbin and /usr/bin.
#   tests/setup_ap_test.sh path/to/setup-ap
set -u
AP="$1"
[ "$(id -u)" = 0 ] || { echo "run as root, in a container"; exit 2; }
failures=0
check() { if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; failures=$((failures + 1)); fi; }
id spacegoat-setup >/dev/null 2>&1 || useradd --system spacegoat-setup
T=/tmp/ap-test; rm -rf "$T"; mkdir -p "$T"
for tool in nmcli nft ip iw; do
  cat > /usr/sbin/$tool <<TOOL
#!/bin/sh
echo "$tool \$*" >> $T/calls
[ -f $T/fail-$tool ] && exit 1
[ "$tool" = iw ] && [ "\$1" = dev ] && printf 'phy#0\n\tInterface wlan0\n\t\tifindex 3\n'
[ "$tool" = iw ] && [ "\$1" = reg ] && printf 'global\ncountry TR: DFS-ETSI\n'
[ "$tool" = nft ] && [ "\$1" = -f ] && cat > $T/rules
# When the fence is taken down: is the access point still on the air?
[ "$tool" = nft ] && [ "\$1" = delete ] && kill -0 "\$(cat /run/spacegoat-setup-ap/hostapd.pid 2>/dev/null)" 2>/dev/null && echo yes >> $T/on-air-at-fence-down
exit 0
TOOL
  chmod 755 /usr/sbin/$tool
done
for tool in dnsmasq hostapd; do
  cat > /usr/sbin/$tool <<TOOL
#!/bin/sh
echo "$tool \$*" >> $T/calls
[ -f $T/fail-$tool ] && exit 1
pid=""
for a in "\$@"; do
  case "\$a" in --pid-file=*) pid="\${a#--pid-file=}" ;; esac
  [ "\$prev" = -P ] && pid="\$a"
  [ "$tool" = hostapd ] && [ -f "\$a" ] && cp "\$a" $T/hostapd.conf.seen
  prev="\$a"
done
sleep 600 &
child=\$!
if [ "$tool" = hostapd ] && [ -f $T/late-pid ]; then ( sleep 1; echo \$child > "\$pid" ) & else echo \$child > "\$pid"; fi
exit 0
TOOL
  chmod 755 /usr/sbin/$tool
done
request() { mkdir -p /run/spacegoat-setup; rm -f /run/spacegoat-setup/ap-request; printf "$1" > /run/spacegoat-setup/ap-request; chown "${2:-spacegoat-setup}" /run/spacegoat-setup/ap-request; chmod 0640 /run/spacegoat-setup/ap-request; }
fresh() { rm -f "$T"/calls "$T"/rules "$T"/fail-* "$T"/hostapd.conf.seen "$T"/on-air-at-fence-down "$T"/late-pid; rm -rf /run/spacegoat-setup-ap; }
calls() { grep -c "$1" "$T/calls" 2>/dev/null; }
line() { grep -n "$1" "$T/calls" | head -1 | cut -d: -f1; }

# ---- a good request: the order of things, and what is left when it ends ----
fresh; request 'SpaceGoat-1a2B\nabcdefghjkmn\n'
sh "$AP" run > "$T/out" 2>&1 &
RUN=$!
for i in $(seq 1 60); do [ -f /run/spacegoat-setup-ap/ok ] && break; sleep 0.2; done
check "the word is left: the setup network is up" '[ "$(cat /run/spacegoat-setup-ap/ok 2>/dev/null)" = wlan0 ]'
check "the radio was taken from NetworkManager first" '[ "$(line "nmcli device set wlan0 managed no")" -lt "$(line "nft -f")" ]'
check "a question for a record the setup network does not have is answered 'none', not refused: a phone waits on a refusal" '[ "$(calls "^dnsmasq .*--local=/#/")" = 1 ]'
check "an address is offered at once, not after three seconds of asking whether it is taken" '[ "$(calls "^dnsmasq .*--no-ping")" = 1 ]'
check "the name server keeps to the setup network's interface, not this machine's own loopback" '[ "$(calls "^dnsmasq .*--except-interface=lo")" = 1 ]'
check "the fence stands before anything is on the air" '[ "$(line "nft -f")" -lt "$(line "^dnsmasq")" ] && [ "$(line "nft -f")" -lt "$(line "^hostapd")" ]'
check "the fence is by interface and lets in the form, DNS and DHCP only" 'grep -q "iifname \"wlan0\" drop" "$T/rules" && grep -q "oifname \"wlan0\" drop" "$T/rules" && grep -q "tcp dport { 53, 80 } accept" "$T/rules" && grep -q "udp dport 67 accept" "$T/rules"'
check "the network announces WPA2-PSK and nothing else" 'grep -qx "wpa_key_mgmt=WPA-PSK" "$T/hostapd.conf.seen" && grep -qx "wpa=2" "$T/hostapd.conf.seen" && grep -qx "rsn_pairwise=CCMP" "$T/hostapd.conf.seen" && ! grep -q SHA256 "$T/hostapd.conf.seen"'
check "its name and password are the request's, its country the system's" 'grep -qx "ssid=SpaceGoat-1a2B" "$T/hostapd.conf.seen" && grep -qx "wpa_passphrase=abcdefghjkmn" "$T/hostapd.conf.seen" && grep -qx "country_code=TR" "$T/hostapd.conf.seen"'
check "phones on it are kept from each other" 'grep -qx "ap_isolate=1" "$T/hostapd.conf.seen"'
check "no command line carries the password" '! grep -q abcdefghjkmn "$T/calls"'
check "the password's file is gone once hostapd has it" '[ ! -e /run/spacegoat-setup-ap/hostapd.conf ]'
check "every name is this machine, for what joined only" 'grep -q "address=/#/10.97.83.1" "$T/calls" && grep -q "interface=wlan0" "$T/calls" && grep -q "bind-interfaces" "$T/calls"'
D="$(cat /run/spacegoat-setup-ap/dnsmasq.pid)"
kill "$(cat /run/spacegoat-setup-ap/hostapd.pid)"; wait $RUN; CODE=$?
check "when the access point ends, so does this, and not as a success" '[ "$CODE" != 0 ]'
check "  the fence is taken down" '[ "$(calls "nft delete table inet spacegoat_setup")" -ge 1 ]'
check "  and only after the access point was off the air and its address gone" '[ ! -e "$T/on-air-at-fence-down" ] && [ "$(grep -n "ip addr flush dev wlan0" "$T/calls" | tail -1 | cut -d: -f1)" -lt "$(grep -n "nft delete table" "$T/calls" | tail -1 | cut -d: -f1)" ] && [ "$(grep -n "nft delete table" "$T/calls" | tail -1 | cut -d: -f1)" -lt "$(grep -n "managed yes" "$T/calls" | tail -1 | cut -d: -f1)" ]'
check "  the radio is given back to NetworkManager" '[ "$(calls "nmcli device set wlan0 managed yes")" -ge 1 ]'
check "  the word is gone" '[ ! -e /run/spacegoat-setup-ap/ok ]'
check "  the other helper is stopped too" '! kill -0 "$D" 2>/dev/null && [ ! -e /run/spacegoat-setup-ap/dnsmasq.pid ]'

# ---- stopped from outside (the unit is stopped) ----
fresh; request 'SpaceGoat-0000\nabcdefghjkmn\n'
sh "$AP" run > "$T/out" 2>&1 &
RUN=$!
for i in $(seq 1 60); do [ -f /run/spacegoat-setup-ap/ok ] && break; sleep 0.2; done
H="$(cat /run/spacegoat-setup-ap/hostapd.pid)"
kill -TERM $RUN; wait $RUN
check "stopped: the access point is stopped, the radio given back, the word gone" '! kill -0 "$H" 2>/dev/null && [ "$(calls "managed yes")" -ge 1 ] && [ ! -e /run/spacegoat-setup-ap/ok ]'
check "  and the fence came down only after the access point was off the air" '[ ! -e "$T/on-air-at-fence-down" ]'

# ---- hostapd says where it is a moment after it has gone to the background ----
fresh; request 'SpaceGoat-0000\nabcdefghjkmn\n'; touch "$T/late-pid"
sh "$AP" run > "$T/out" 2>&1 &
RUN=$!
for i in $(seq 1 80); do [ -f /run/spacegoat-setup-ap/ok ] && break; sleep 0.2; done
check "a pid file that comes late is waited for: the network is up, not taken for ended" '[ -f /run/spacegoat-setup-ap/ok ] && kill -0 $RUN 2>/dev/null && kill -0 "$(cat /run/spacegoat-setup-ap/hostapd.pid 2>/dev/null)" 2>/dev/null'
H="$(cat /run/spacegoat-setup-ap/hostapd.pid 2>/dev/null)"
kill -TERM $RUN; wait $RUN
check "  and when it is stopped the access point is stopped, before the fence comes down" '! kill -0 "$H" 2>/dev/null && [ ! -e "$T/on-air-at-fence-down" ]'
check "  and the radio is taken off the air by itself as well, before the fence comes down" '[ "$(grep -n "ip link set dev wlan0 down" "$T/calls" | tail -1 | cut -d: -f1)" -lt "$(grep -n "nft delete table" "$T/calls" | tail -1 | cut -d: -f1)" ]'

# ---- the request is read once, and only as far as a request goes ----
fresh; mkdir -p /run/spacegoat-setup; rm -f /run/spacegoat-setup/ap-request
head -c 1000000 /dev/zero | tr '\0' 'a' > /run/spacegoat-setup/ap-request; chown spacegoat-setup /run/spacegoat-setup/ap-request; chmod 0640 /run/spacegoat-setup/ap-request
sh "$AP" run > "$T/out" 2>&1; CODE=$?
check "a request that is far too long: nothing is opened" '[ "$CODE" != 0 ] && [ "$(calls "^hostapd")" = 0 ]'
fresh; rm -f /run/spacegoat-setup/ap-request; mkfifo /run/spacegoat-setup/ap-request; chown spacegoat-setup /run/spacegoat-setup/ap-request
timeout 20 sh "$AP" run > "$T/out" 2>&1; CODE=$?
check "a pipe in the request's place does not hold the unit: nothing is opened" '[ "$CODE" != 0 ] && [ "$CODE" != 124 ] && [ "$(calls "^hostapd")" = 0 ]'
rm -f /run/spacegoat-setup/ap-request
check "the request's place is opened once by the script, not once per check" '[ "$(grep -c "\$request" "$AP")" -le 4 ]'

# ---- what is not a request opens nothing ----
bad() {
  fresh; request "$2" "${3:-spacegoat-setup}"
  sh "$AP" run > "$T/out" 2>&1; CODE=$?
  check "$1: nothing is opened" '[ "$CODE" != 0 ] && [ "$(calls "^hostapd")" = 0 ] && [ "$(calls "managed no")" = 0 ] && [ ! -e /run/spacegoat-setup-ap/ok ]'
}
bad "another name" 'Free-WiFi\nabcdefghjkmn\n'
bad "a name with five characters after the dash" 'SpaceGoat-12345\nabcdefghjkmn\n'
bad "a name with a space in it" 'SpaceGoat-1 34\nabcdefghjkmn\n'
bad "a password one short" 'SpaceGoat-1234\nabcdefghjkm\n'
bad "a password one long" 'SpaceGoat-1234\nabcdefghjkmnp\n'
bad "a password with a capital" 'SpaceGoat-1234\nAbcdefghjkmn\n'
bad "a password with a setting after it on its line" 'SpaceGoat-1234\nabcdefghjkmn wpa=0\n'
bad "a third line that would be a setting" 'SpaceGoat-1234\nabcdefghjkmn\nwpa=0\n'
bad "one line" 'SpaceGoat-1234\n'
bad "an empty request" ''
bad "a request that is not the setup service's own" 'SpaceGoat-1234\nabcdefghjkmn\n' root
fresh; rm -f /run/spacegoat-setup/ap-request; printf 'SpaceGoat-1234\nabcdefghjkmn\n' > "$T/elsewhere"; chown spacegoat-setup "$T/elsewhere"; ln -s "$T/elsewhere" /run/spacegoat-setup/ap-request
sh "$AP" run > "$T/out" 2>&1; CODE=$?
check "a link in the request's place: nothing is opened" '[ "$CODE" != 0 ] && [ "$(calls "^hostapd")" = 0 ]'
fresh; rm -f /run/spacegoat-setup/ap-request
sh "$AP" run > "$T/out" 2>&1; CODE=$?
check "no request at all: nothing is opened" '[ "$CODE" != 0 ] && [ "$(calls "^hostapd")" = 0 ]'

# ---- a step that fails is rolled back ----
step() {
  fresh; request 'SpaceGoat-1234\nabcdefghjkmn\n'; touch "$T/fail-$1"
  sh "$AP" run > "$T/out" 2>&1; CODE=$?
  check "$2" "[ \"\$CODE\" != 0 ] && [ ! -e /run/spacegoat-setup-ap/ok ] && $3"
}
step nft "the fence cannot be put up: nothing goes on the air, the radio is given back" '[ "$(calls "^hostapd")" = 0 ] && [ "$(calls "^dnsmasq")" = 0 ] && [ "$(calls "managed yes")" -ge 1 ]'
step hostapd "hostapd does not start: the fence comes down, the radio is given back" '[ "$(calls "nft delete table")" -ge 1 ] && [ "$(calls "managed yes")" -ge 1 ] && [ ! -e /run/spacegoat-setup-ap/dnsmasq.pid ]'
step dnsmasq "dnsmasq does not start: hostapd is not started, the radio is given back" '[ "$(calls "^hostapd")" = 0 ] && [ "$(calls "managed yes")" -ge 1 ]'
step nmcli "NetworkManager does not let go of the radio: nothing is opened" '[ "$(calls "^hostapd")" = 0 ] && [ "$(calls "nft -f")" = 0 ]'
fresh; request 'SpaceGoat-1234\nabcdefghjkmn\n'; printf '#!/bin/sh\necho "iw $*" >> %s/calls\nexit 0\n' "$T" > /usr/sbin/iw
sh "$AP" run > "$T/out" 2>&1; CODE=$?
check "a machine with no wireless interface: nothing is opened" '[ "$CODE" != 0 ] && [ "$(calls "^hostapd")" = 0 ] && [ "$(calls "managed no")" = 0 ]'

echo "$failures failed"
[ "$failures" = 0 ]
