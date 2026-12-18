# pushine3

pushine3 makes a Maschine+ act as an Ableton Push 3. The Maschine+ runs the developer image and connects to the
computer through its USB-B port. Live 12 detects it as a Push 3 and shows the Push screen on the Maschine+
displays. The knobs, buttons, pads and touch strip work as Push controls.

[![The Maschine+ and Push 3 controls side by side](docs/maschine-push3-mapping.jpg)](docs/maschine-push3-mapping.pdf)

The [mapping PDF](docs/maschine-push3-mapping.pdf) shows which Maschine+ controls match which Push 3 controls.
[`docs/MAPPING.md`](docs/MAPPING.md) lists what each Maschine+ control does.

## Install

1. Start the Maschine+ from the USB drive with the developer image.

2. Log in. The right display shows a text console with `root` logged in: connect a USB keyboard to the USB-A port
   and type there. After step 3 you can use `ssh root@maschine-plus.local` from the computer instead. It asks for no
   password.

3. Connect the Maschine+ to the network. Use one of these:

   - Wi-Fi:

     ```sh
     nmcli device wifi connect "<network name>" password "<password>"
     ```

   - A USB Ethernet adapter in the USB-A port: NetworkManager configures it when you connect the cable.

   - USB networking through the USB-B port: run `ni-system-tools-cli otg set ethernet` and connect the USB-B port
     to the computer. This connection ends when pushine3 starts, because pushine3 then uses the same port.

4. Clone the repository:

   ```sh
   git clone <repository URL> /data/pushine3
   ```

5. Run the install script:

   ```sh
   cd /data/pushine3
   ./install.sh
   ```

   The script builds pushine3 and turns off the hardware demo and the text console. It then installs the
   `pushine3` service, enables it, and starts it. The service also starts at every boot. `./install.sh --no-start`
   waits for the next boot instead of starting the service now.

6. Connect the USB-B port to the computer and start Live 12. Live shows its Push screen on the Maschine+.

Logs: `journalctl -u pushine3 -f`. To remove pushine3 and turn the demo and the console on again, run
`./install.sh --uninstall`.

## Update

```sh
cd /data/pushine3
git pull
./install.sh
```

If Live does not show the Push screen after pushine3 restarts, restart Live.

## Run by hand

To see the debug log, stop the service and run pushine3 in the foreground:

```sh
ssh root@maschine-plus.local systemctl stop pushine3
ssh -t root@maschine-plus.local /data/pushine3/gadget/push3-gadget.sh run -v
```

Ctrl-C stops pushine3. On every exit, the script restores the USB port, the display layout and the services that it
stopped. Then use `systemctl start pushine3` to start the service again.

## Files

- [`install.sh`](install.sh): build, and install the service
- [`src/pushine3d.c`](src/pushine3d.c): USB function, display, handshake, panel and MIDI I/O
- [`src/surface.c`](src/surface.c): control mapping, LEDs and status text
- [`src/draw.c`](src/draw.c): text and shapes for the status bands and the power off dialog
- [`gadget/push3-gadget.sh`](gadget/push3-gadget.sh): USB gadget and display setup, and restore
- [`docs/MAPPING.md`](docs/MAPPING.md): what each Maschine+ control does
- [`docs/maschine-push3-mapping.pdf`](docs/maschine-push3-mapping.pdf): the mapping on photos of both devices
- [`docs/maschine-push3-mapping.jpg`](docs/maschine-push3-mapping.jpg): page 1 of the PDF, for this README
- [`docs/PROTOCOL.md`](docs/PROTOCOL.md): what Live expects from a Push 3
