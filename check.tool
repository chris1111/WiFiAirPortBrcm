#!/bin/bash
# After a boot with the kext (double-click): writes WAB-132.txt on the Desktop.
# The file holds the names of the networks around you.
OUT="$HOME/Desktop/WAB-132.txt"
echo "Please wait, this can take two or three minutes. The speed of the Wi-Fi is measured first."
{
    sw_vers; uname -v; nvram boot-args 2>/dev/null
    echo; echo "== speed of the Wi-Fi (macOS 12 and later, Apple's own test)"
    WIFI="$(networksetup -listallhardwareports | awk '/Hardware Port: Wi-Fi/ { getline; print $2; exit }')"
    echo "interface: $WIFI"; route -n get default 2>/dev/null | grep interface
    if command -v networkQuality >/dev/null && [ -n "$WIFI" ]; then
        networkQuality -v -I "$WIFI" >"${TMPDIR:-/tmp}/wab-speed" 2>&1 & TEST=$!
        for SECOND in $(seq 1 70); do kill -0 $TEST 2>/dev/null || break; sleep 1; done
        kill $TEST 2>/dev/null; wait $TEST 2>/dev/null
        grep -vE "^[[:space:]]*$" "${TMPDIR:-/tmp}/wab-speed" | tr '\r' '\n' | tail -n 25; rm -f "${TMPDIR:-/tmp}/wab-speed"
        sleep 3
    fi
    echo; echo "== driver"
    ioreg -r -c com_chris1111_WiFiAirPortBrcm -d 3 -l -w 0
    echo; echo "== sleep"
    sysctl kern.boottime kern.sleeptime kern.waketime
    pmset -g | grep -iE "hibernatemode|standby|womp|powernap|tcpkeepalive"
    pmset -g log | grep -E "Entering Sleep|Wake from|DarkWake|WiFiAirPortBrcm|Kernel Client Acks|[Ff]ailure" | tail -n 30 | cut -c1-260
    /usr/bin/log show --last 1h --style compact --predicate 'process == "kernel" AND eventMessage CONTAINS "WiFiAirPortBrcm"' 2>/dev/null | cut -c1-200 | tail -n 80
    echo; echo "== kexts"
    kmutil showloaded 2>/dev/null | grep -iE "chris1111|80211|AirPort|Skywalk"
    echo; echo "== Wi-Fi in macOS"
    networksetup -listallhardwareports | grep -A1 -i "wi-fi"
    system_profiler SPAirPortDataType | head -60
    echo; echo "== Wi-Fi in the menu bar"
    defaults -currentHost read com.apple.controlcenter 2>/dev/null | grep -i wifi
    defaults read com.apple.controlcenter 2>/dev/null | grep -i wifi
    echo; echo "== network"
    scutil --nwi
    netstat -ibn | sed -n "1p;/^en/p"
    echo; echo "== AirDrop"
    ifconfig awdl0
    ioreg -r -c com_chris1111_WiFiAirPortBrcm_AirLink -d 2 -l -w 0
    ioreg -r -c com_chris1111_WiFiAirPortBrcm -d 1 -l -w 0 | grep '"AirLink'
    ndp -an 2>/dev/null | grep awdl
    INFO=; [ "$(uname -r | cut -d. -f1)" = 20 ] && INFO=--info
    /usr/bin/log show $INFO --last 10m --style compact --predicate '(process == "wifip2pd" OR process == "sharingd") AND (eventMessage CONTAINS[c] "awdl" OR eventMessage CONTAINS[c] "airdrop")' 2>/dev/null | grep -vE "ToneLibrary|sharing:xpc" | cut -c1-300 | tail -n 500
    echo; echo "== names and services"
    /usr/bin/log show --info --last 6m --style compact --predicate '(process == "mDNSResponder" AND (eventMessage CONTAINS[c] "awdl" OR eventMessage CONTAINS[c] "D2D")) OR (process == "wifip2pd" AND subsystem != "com.apple.launchservices" AND subsystem != "com.apple.xpc")' 2>/dev/null | grep -vE "LSBundleRecord|xD2DMapToTransportType|XPCSession" | cut -c1-240 | tail -n 350
    echo; echo "== other programs on the direct link"
    /usr/bin/log show --info --last 10m --style compact --predicate 'process != "wifip2pd" AND process != "sharingd" AND process != "mDNSResponder" AND process != "airportd" AND process != "log" AND (eventMessage CONTAINS "awdl0" OR eventMessage CONTAINS[c] "applicationservicepairing" OR eventMessage CONTAINS[c] "appsvcprepair" OR eventMessage CONTAINS[c] "_asquic" OR eventMessage CONTAINS "sharingd.AirDrop")' 2>/dev/null | cut -c1-300 | tail -n 300
    echo; echo "== Bluetooth"
    system_profiler SPBluetoothDataType 2>/dev/null | grep -iE "state|chipset|firmware|vendor|product|transport|discoverable|services" | head -n 12
    defaults read /Library/Preferences/com.apple.MobileBluetooth.debug 2>/dev/null
    /usr/bin/log show --info --last 10m --style compact --predicate 'process == "bluetoothd" AND (eventMessage CONTAINS[c] "advertis") AND (eventMessage CONTAINS[c] "error" OR eventMessage CONTAINS[c] "fail" OR eventMessage CONTAINS[c] "start" OR eventMessage CONTAINS[c] "support" OR eventMessage CONTAINS[c] "override")' 2>/dev/null | cut -c1-240 | tail -n 60
    echo; echo "== wifip2pd"
    ps -axo pid,etime,comm | grep -i "[w]ifip2pd"
    /usr/bin/log show --last boot --style compact --predicate 'process == "wifip2pd" AND subsystem != "com.apple.launchservices" AND eventMessage MATCHES[c] ".*(interface|Wi-Fi|bind|capabilit|driver).*"' 2>/dev/null | cut -c1-260 | head -n 120
    echo; echo "== airportd"
    /usr/bin/log show --last 5m --style compact --predicate 'process == "airportd" AND (eventMessage CONTAINS[c] "err" OR eventMessage CONTAINS[c] "fail" OR eventMessage CONTAINS "IOServiceOpen" OR eventMessage CONTAINS[c] "associat")' 2>/dev/null | cut -c1-400 | tail -n 400
    if [ "$(uname -r | cut -d. -f1)" -lt 23 ]; then
        AIRPORT=/System/Library/PrivateFrameworks/Apple80211.framework/Versions/Current/Resources/airport
        echo; echo "== airport: connection and networks around"
        "$AIRPORT" -I; "$AIRPORT" -s
        ioreg -r -c com_chris1111_WiFiAirPortBrcm -d 1 -l -w 0 | grep '"Requests"'
        echo; echo "== direct link in the Wi-Fi log"
        grep -hE "AWDL|awdl|P2P|p2p|IPv6 LL" /var/log/wifi.log 2>/dev/null | cut -c1-240 | tail -n 80
        echo; echo "== airportd, everything (macOS 11 to 13)"
        /usr/bin/log show --last 10m --style compact --predicate 'process == "airportd"' 2>/dev/null | grep -v corewifi | cut -c1-300 | tail -n 300
    fi
} > "$OUT" 2>&1
open -R "$OUT"
echo "Done: $OUT"
