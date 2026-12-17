#!/bin/sh
# Installs pushine3 as a service on the Maschine+ developer image, from the directory that holds this script.
#
#   ./install.sh               build, switch the demo and the text console off, enable and start pushine3
#   ./install.sh --no-start    the same, but pushine3 starts at the next boot
#   ./install.sh --uninstall   remove pushine3, and enable the services that were enabled before the first install
set -eu

DIR=$(cd "$(dirname "$0")" && pwd)
UNIT=/etc/systemd/system/pushine3.service
OTHERS="ni-maschine-plus-demo ni-mh1071-console"
BEFORE=/var/lib/pushine3/enabled-before      # which of $OTHERS were enabled before the first install

die() { echo "install.sh: $*" >&2; exit 1; }

[ "$(id -u)" = 0 ] || die "run as root"
grep -q "ni-maschine-plus-developer" /etc/os-release || die "this is not the Maschine+ developer image"

case "${1:-}" in
--uninstall)
    if [ -e "$UNIT" ]; then
        systemctl disable --now pushine3 || die "stop pushine3 failed: the other services stay off"
        rm -f "$UNIT"
        systemctl daemon-reload
    fi
    enable=$OTHERS
    [ -e "$BEFORE" ] && enable=$(tr '\n' ' ' < "$BEFORE")
    for s in $enable; do systemctl enable --now "$s" || echo "install.sh: enable $s failed" >&2; done
    rm -f "$BEFORE"
    echo "pushine3 is removed. Enabled again: ${enable:-nothing}"
    exit 0
    ;;
""|--no-start)
    ;;
*)
    echo "usage: $0 [--no-start | --uninstall]" >&2
    exit 2
    ;;
esac

make -C "$DIR"

cat > "$UNIT" <<EOF
[Unit]
Description=pushine3: the Maschine+ as an Ableton Push 3 on the USB OTG port
Conflicts=ni-maschine-plus-demo.service ni-mh1071-console.service
After=dbus.service ni-maschine-plus-demo.service ni-mh1071-console.service
# pushine3d exits 1 when a device it needs is missing or gone: retry for a while, then give up
StartLimitIntervalSec=300
StartLimitBurst=10

[Service]
Type=simple
ExecStartPre=$DIR/gadget/push3-gadget.sh start
ExecStart=$DIR/pushine3d --ready-file /run/pushine3/ready
ExecStartPost=$DIR/gadget/push3-gadget.sh bind
ExecStopPost=$DIR/gadget/push3-gadget.sh stop
Restart=on-failure
RestartSec=3
TimeoutStopSec=30

[Install]
WantedBy=multi-user.target
EOF

if [ ! -e "$BEFORE" ]; then
    mkdir -p "$(dirname "$BEFORE")"
    for s in $OTHERS; do
        if systemctl -q is-enabled "$s" 2>/dev/null; then echo "$s"; fi
    done > "$BEFORE"
fi
systemctl daemon-reload
systemctl enable pushine3
# shellcheck disable=SC2086 # one argument per service
systemctl disable $OTHERS 2>/dev/null || true
echo "Logs: journalctl -u pushine3 -f"
if [ "${1:-}" = --no-start ]; then
    echo "pushine3 starts at the next boot."
    exit 0
fi
# The last step: starting pushine3 stops the demo and the text console on the displays (Conflicts=)
echo "Starting pushine3. The text console leaves the display, and a USB network connection on the OTG port ends."
systemctl restart pushine3
