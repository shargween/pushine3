#!/bin/sh
# Sets the Maschine+'s USB OTG port up as an Ableton Push 3, and takes it down again.
#
#   push3-gadget.sh run [ARGS]  all in the foreground: set up, run pushine3d ARGS, restore on any exit
#   push3-gadget.sh start       for a service: set up (pushine3d then runs as the service's main process)
#   push3-gadget.sh bind        for a service: bind the gadget once pushine3d is ready
#   push3-gadget.sh stop        for a service, after pushine3d has exited: restore
#
# Set up records what it changes in $RUN/state (NI's OTG functions, the services it stops). Restore puts back
# exactly that, and is safe to run more than once.
#
# The gadget (configfs, /sys/kernel/config/usb_gadget/push3):
#   device   0x2982:0x1969 (Ableton Push 3), class 0xEF/0x02/0x01, product "Ableton Push 3"
#   ffs.push3   interface 0: vendor class, bulk OUT 0x01 + IN 0x81 (display and handshake), served by pushine3d
#   midi.push3  interfaces 1, 2: USB MIDI, three ports (Live, User, External), ALSA card "Push3"
set -eu

G=/sys/kernel/config/usb_gadget/push3
FFS=/dev/ffs-push3
ROLE=/sys/class/usb_role/intel_xhci_usb_sw-role-switch/role
BIN=${PUSHINE3D:-$(cd "$(dirname "$0")/.." && pwd)/pushine3d}
RUN=/run/pushine3
STATE=$RUN/state
SERIAL=${PUSH3_SERIAL:-M3P0000001}
SERVICES="ni-maschine-plus-demo ni-mh1071-console"

log() { echo "push3-gadget: $*" >&2; }

# ---------------------------------------------------------------------------------------------------------------
# Set up

save_state() {
    mkdir -p "$RUN"
    rm -f "$RUN/ready"
    [ -e "$STATE" ] && return 0          # an earlier set up was not restored: keep what it recorded
    : > "$STATE.new"
    for s in $SERVICES; do
        if systemctl -q is-active "$s"; then echo "service $s" >> "$STATE.new"; fi
    done
    echo "role $(cat "$ROLE")" >> "$STATE.new"
    # At boot, the NI system service may not answer yet
    otg=
    for _ in $(seq 10); do otg=$(ni-system-tools-cli otg status 2>/dev/null) && break; sleep 1; done
    [ -n "$otg" ] || log "the NI system service does not report the OTG functions: they stay off afterwards"
    for f in $otg; do
        case "$f" in mass-storage|midi|ethernet) echo "otg $f" >> "$STATE.new" ;; esac
    done
    mv "$STATE.new" "$STATE"
}

displays_single() {
    for s in $SERVICES; do systemctl stop "$s" 2>/dev/null || true; done
    if [ "$(cat /sys/class/graphics/fb0/name 2>/dev/null)" != ni_mh1071_displ ]; then
        modprobe -r ni_mh1071_display
        modprobe ni_mh1071_display layout=single
    fi
    # The kernel's text console binds to the framebuffer when the driver loads: detach it
    for vt in /sys/class/vtconsole/vtcon*; do
        if grep -q "frame buffer" "$vt/name"; then echo 0 > "$vt/bind"; fi
    done
}

gadget_create() {
    modprobe libcomposite
    modprobe usb_f_fs
    modprobe usb_f_midi
    # NI's own OTG gadget (ethernet, MIDI, mass storage) shares the controller: it must not hold it
    for udc in /sys/kernel/config/usb_gadget/*/UDC; do
        [ "$udc" = "$G/UDC" ] && continue
        [ -n "$(cat "$udc" 2>/dev/null)" ] || continue
        log "switching NI's OTG gadget off"
        ni-system-tools-cli otg off
        break
    done
    echo device > "$ROLE"
    # The device controller appears once the port is in device mode
    for _ in $(seq 50); do [ -n "$(ls /sys/class/udc 2>/dev/null)" ] && break; sleep 0.1; done
    [ -n "$(ls /sys/class/udc 2>/dev/null)" ] || { log "no USB device controller"; return 1; }

    mkdir -p "$G"
    echo 0x2982 > "$G/idVendor"
    echo 0x1969 > "$G/idProduct"
    echo 0x0100 > "$G/bcdDevice"
    echo 0x0200 > "$G/bcdUSB"
    echo 0xEF > "$G/bDeviceClass"
    echo 0x02 > "$G/bDeviceSubClass"
    echo 0x01 > "$G/bDeviceProtocol"
    mkdir -p "$G/strings/0x409"
    echo "Ableton AG" > "$G/strings/0x409/manufacturer"
    echo "Ableton Push 3" > "$G/strings/0x409/product"
    echo "$SERIAL" > "$G/strings/0x409/serialnumber"

    mkdir -p "$G/configs/c.1/strings/0x409"
    echo "Push 3" > "$G/configs/c.1/strings/0x409/configuration"
    echo 0xC0 > "$G/configs/c.1/bmAttributes"      # self-powered: the Maschine+ has its own supply
    echo 2 > "$G/configs/c.1/MaxPower"

    # Interface 0 first: the Push3 helper claims interface 0 for the display
    mkdir -p "$G/functions/ffs.push3"
    mkdir -p "$G/functions/midi.push3"
    echo Push3 > "$G/functions/midi.push3/id"
    echo 3 > "$G/functions/midi.push3/in_ports"
    echo 3 > "$G/functions/midi.push3/out_ports"
    [ -e "$G/configs/c.1/ffs.push3" ] || ln -s "$G/functions/ffs.push3" "$G/configs/c.1/"
    [ -e "$G/configs/c.1/midi.push3" ] || ln -s "$G/functions/midi.push3" "$G/configs/c.1/"

    mkdir -p "$FFS"
    mountpoint -q "$FFS" || mount -t functionfs push3 "$FFS"
}

gadget_bind() {
    # pushine3d creates the ready file after it has written the FunctionFS descriptors
    for _ in $(seq 100); do [ -e "$RUN/ready" ] && break; sleep 0.1; done
    [ -e "$RUN/ready" ] || { log "pushine3d did not get ready"; return 1; }
    udc=$(ls /sys/class/udc | head -n 1)
    echo "$udc" > "$G/UDC"
    log "bound to $udc"
}

# ---------------------------------------------------------------------------------------------------------------
# Restore: every step runs, whatever failed before it

gadget_remove() {
    [ -d "$G" ] || return 0
    [ -z "$(cat "$G/UDC" 2>/dev/null)" ] || echo "" > "$G/UDC" || log "unbind the gadget failed"
    rm -f "$G/configs/c.1/ffs.push3" "$G/configs/c.1/midi.push3"
    rmdir "$G/configs/c.1/strings/0x409" "$G/configs/c.1" || log "remove the gadget configuration failed"
    if mountpoint -q "$FFS"; then umount "$FFS" || log "umount $FFS failed"; fi
    rmdir "$G/functions/ffs.push3" "$G/functions/midi.push3" || log "remove the gadget functions failed"
    rmdir "$G/strings/0x409" "$G" || log "remove the gadget failed"
}

# pushine3d takes the panel's HID interface from its kernel driver and gives it back when it exits cleanly. After
# a crash or a SIGKILL the interface has no driver: bind it again.
panel_rebind() {
    for d in /sys/bus/usb/devices/*:*; do
        [ "$(cat "$d/../idVendor" 2>/dev/null)" = 17cc ] || continue
        [ "$(cat "$d/../idProduct" 2>/dev/null)" = 1820 ] || continue
        [ "$(cat "$d/bInterfaceClass" 2>/dev/null)" = 03 ] || continue
        [ -e "$d/driver" ] || echo "$(basename "$d")" > /sys/bus/usb/drivers/usbhid/bind 2>/dev/null
    done
}

restore() {
    set +e
    gadget_remove
    role=$(sed -n 's/^role //p' "$STATE" 2>/dev/null)
    echo "${role:-host}" > "$ROLE" || log "set the USB role to ${role:-host} failed"
    panel_rebind
    if [ "$(cat /sys/class/graphics/fb0/name 2>/dev/null)" = ni_mh1071_displ ]; then
        modprobe -r ni_mh1071_display || log "display driver busy: it stays in the single layout"
        modprobe ni_mh1071_display
    fi
    if [ -e "$STATE" ]; then
        functions=$(sed -n 's/^otg //p' "$STATE" | tr '\n' ' ')
        # shellcheck disable=SC2086 # one argument per function
        if [ -n "$functions" ]; then
            ni-system-tools-cli otg set $functions || log "switch NI's OTG gadget on ($functions) failed"
        fi
        for s in $(sed -n 's/^service //p' "$STATE"); do systemctl start "$s" || log "start $s failed"; done
        rm -f "$STATE"
    fi
    rm -f "$RUN/ready"
}

# Stops pushine3d and waits until it has exited: the gadget and the display driver stay busy until then
alive() {
    state=$(awk '{ print $3 }' "/proc/$1/stat" 2>/dev/null)
    [ -n "$state" ] && [ "$state" != Z ]
}

stop_daemon() {
    [ -n "${pid:-}" ] || return 0
    kill "$pid" 2>/dev/null
    for _ in $(seq 50); do alive "$pid" || break; sleep 0.1; done
    if alive "$pid"; then
        log "pushine3d did not stop: killing it"
        kill -9 "$pid" 2>/dev/null
    fi
    wait "$pid" 2>/dev/null
    pid=
}

# ---------------------------------------------------------------------------------------------------------------

case "${1:-}" in
run)
    shift
    pid=
    # When the ssh session ends, stderr goes away: the restore must not die on a failed log line
    trap 'trap "" INT TERM HUP PIPE; set +e; stop_daemon; restore' EXIT
    trap 'exit 130' INT TERM HUP
    save_state
    displays_single
    gadget_create
    "$BIN" --ready-file "$RUN/ready" "$@" &
    pid=$!
    gadget_bind
    wait "$pid" || true
    pid=
    ;;
start)
    save_state
    displays_single
    gadget_create
    ;;
bind)
    gadget_bind
    ;;
stop)
    restore
    ;;
*)
    echo "usage: $0 run [pushine3d arguments] | start | bind | stop" >&2
    exit 2
    ;;
esac
