# iCharger bridge for ESP32-S3

Without a board, the same bridge runs as a [Docker container on Linux](../bridge-linux/README.md).

Reads an iCharger over USB and publishes what it reads to your MQTT server: live values, states, alerts, the
charger setup and the memories. By itself the only thing it writes is which memory is selected, which is needed to read
one. It can also take a few [commands](#commands) over MQTT, which are off until you switch them on, and MQTT cannot
start a charge or change a setting. The web editor can, once you switch on [website control over network](#website-control-over-network) or [Bluetooth](#bluetooth).

**Experimental.** Tried on an ESP32-S3 board with an idle DX12 (firmware 1.19): Wi-Fi, MQTT, live values, the charger
setup and the memories worked. Not tried: a running charge or discharge, a DX8, a balance lead and a server with TLS.
DX8, DX12, DX6 and S6 are read in full; another model only gives its live values. An S6 has one channel, so nothing is
published under `ch/2/` (from firmware 0.7; not tried with an S6 on a board).

## Wiring (ESP32-S3 Super Mini)
The S3 is needed: the C3 Super Mini has no USB host.

- The board's USB-C port goes to the charger's USB port: the charger's usual cable, with a USB-C OTG adapter on the
  board's end if the cable ends in USB-A.
- Power the board through its **5V** and **GND** pins from a 5 V supply (500 mA or more). On the usual Super Mini the 5V pin
  is wired straight to the USB-C connector, so the charger gets its 5 V from there. This comes from published pinouts and
  schematics; boards differ, so measure 5 V on the USB-C side if the charger does not show up.
- **Keep that supply apart from the charger's.** A step-down converter such as the Mini560 Pro is not isolated: fed from
  the charger's input supply, it lets the USB cable join the charger's ground to that supply a second time. In a test, a
  regenerative discharge from one channel to the other then fell to almost no current, and held with the bridge on a
  separate battery. Use a supply of its own (a battery that is not on the charger, a USB power bank or a phone charger),
  or put an isolated 5 V to 5 V converter, rated 5 W, between the step-down converter and the board (not tried yet).
  A diode does not help, because the grounds stay connected. Never take power from a battery on a channel.
- Never connect the 5 V supply and a computer at the same time: with no diode, they would feed each other.
- The usual board is an ESP32-S3FH4R2 (4 MB flash). The firmware needs 4 MB and no PSRAM.
- USB D- is GPIO19 and D+ is GPIO20. The log comes out of the **TX** pin (GPIO43) at 115200 baud, not over USB.

## Download
The [releases](https://github.com/k8sonlab/configmycharger/releases) named `esp32-v…` have two files. They are made
when a change to `main` raises `PROJECT_VER` in `CMakeLists.txt`, apart from the site's releases.

- `icharger-bridge-esp32s3-VERSION-full.bin` for a new board, written over USB at `0x0` (see below). It overwrites any
  settings.
- `icharger-bridge-esp32s3-VERSION-update.bin` for a bridge that runs already, sent from its setup page. Never write this
  one over USB at `0x0` or `0x10000`.

## Flashing
Take 5 V off the pins. Hold **BOOT**, plug the board into the computer, let go. Then either

- in Chrome or Edge, open <https://espressif.github.io/esptool-js/>, connect, and write `icharger-bridge-s3.bin` at address `0x0`, or
- `python -m esptool --chip esp32s3 write_flash 0x0 icharger-bridge-s3.bin` (or the `-full.bin` file of a release)

To build it yourself, with [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) 5.5:

    cd esp32
    idf.py build
    idf.py merge-bin -o icharger-bridge-s3.bin   # written to build/; for a new board, it overwrites the settings
    cd build                                     # and the two parts for updating over USB:
    python -m esptool --chip esp32s3 merge_bin -o icharger-bridge-s3-boot.bin 0x0 bootloader/bootloader.bin 0x8000 partition_table/partition-table.bin
    python -m esptool --chip esp32s3 merge_bin --target-offset 0x10000 -o icharger-bridge-s3-usb.bin 0x10000 ota_data_initial.bin 0x20000 icharger_bridge.bin

## Setup
1. Without settings the bridge opens the Wi-Fi network `icharger-bridge-xxxx`, password `icharger-setup`.
2. Join it and open <http://192.168.4.1>.
3. Enter your Wi-Fi (2.4 GHz), the MQTT server, the topic prefix and a password for this page, and **Save**. Then
   **Restart now**. The time server is `pool.ntp.org` unless you give your own.

The settings are in groups that open on a click. **Save** takes them into use at once: only the Wi-Fi name, its password
and the device name wait for a restart, and the page then offers **Restart now**. **Restart the bridge** is at the
bottom of the page at any time. When the MQTT server cannot be used, the page says why under Status: a refused user or
password, a name that is not found, a server that does not answer, or a certificate that does not match.

**Device name** is what your router's DHCP list shows for the bridge, `icharger-bridge` unless you give your own (up
to 32 letters, digits and hyphens). Give each bridge its own when you have more than one.

**Send to MQTT** on the page is on. Switched off, the bridge needs no server: it joins the Wi-Fi, reads the charger and
serves its page, and publishes nothing. Commands then do not work either.

The page is then at the address your router gives the bridge (also in the `bridge` topic), user `admin`. Holding
**BOOT** for five seconds erases all settings.

The page is plain HTTP, and the settings, passwords included, are stored unencrypted on the board.

## Away from your Wi-Fi
**The bridge's own Wi-Fi** (from firmware 0.8; not tried on a board). When your Wi-Fi cannot be joined for 30 seconds,
the bridge opens `icharger-bridge-xxxx`. Its password is the setup page's password (`icharger-setup` while there is
none). The page takes 8 to 63 characters; a longer password from an older version has to be changed at the next save,
and until then the network keeps `icharger-setup`. A password changed while this network is open is used after a restart. The setup page is at `http://192.168.4.1`, and the editor
reaches the charger there too, with [website control](#website-control-over-network) switched on: pick **Network** and
give `192.168.4.1`.

- This network has no internet, so MQTT does not work on it, nor does anything else that needs the internet.
- Open the editor (or install it) once with internet, so that it opens without.
- A phone may ask what to do with a Wi-Fi without internet: stay connected. If the editor still finds no bridge, turn
  mobile data off.
- While anyone is on this network the bridge does not look for your Wi-Fi. Once they leave, it looks again every 30
  seconds and closes its own network when it has joined.
- The bridge takes two devices at a time on it.
- **Two short presses of BOOT** (within half a second) open it at any time, also while your Wi-Fi is there, which stays
  connected. Two more, or a restart, close it again; without your Wi-Fi it stays open, as it is needed then.

**A phone's hotspot.** Give the hotspot's name and password as the bridge's Wi-Fi (2.4 GHz). A hotspot with the same
name and password as your home Wi-Fi is joined without changing anything. The phone then reaches the bridge at the
address it gave it: the setup page is there, and **Network** on the editor. There is no name to use in its place, so
look the address up in the phone's hotspot settings (not every phone shows it). With mobile data on, MQTT works with a
server on the internet, not with one on your home network. Not tried.

[Bluetooth](#bluetooth) needs no network at all.

## Updating and backup
A new version can be sent from the setup page: **Update**, choose the `-update.bin` file of a release (after a build,
`build/icharger_bridge.bin`), and the bridge restarts with it. The settings stay.

- It needs a password on the page, and is refused while a channel is running.
- An upload that breaks off, or a file that is damaged or not the bridge's, leaves the running version in place.
- A new version is on trial until the bridge is on the Wi-Fi or you have opened its page. If it crashes, is unplugged
  before that, or gets neither within three minutes, the version before comes back.

The setup page can also save the settings to a file (**Download the settings**) and restore them, also on a board that
was just flashed: join its setup network and use **Restore**. The file holds the Wi-Fi, MQTT and page passwords in
readable form.

### Moving a board with room for one program
A board whose setup page has no **Update** was flashed with a build from before release 0.1. It is moved over USB once. The settings are at `0x9000`
(length `0x6000`) in both layouts and can stay where they are. Hold **BOOT**, plug the board into the computer, let go,
and write these two parts (built as under [Flashing](#flashing)), without erasing the flash:

    python -m esptool --chip esp32s3 write_flash 0x0 icharger-bridge-s3-boot.bin 0x10000 icharger-bridge-s3-usb.bin

To keep a copy of the settings first:

    python -m esptool --chip esp32s3 read_flash 0x9000 0x6000 settings.bin

and, if they were lost, put them back with `write_flash 0x9000 settings.bin`. That file holds the passwords too.

On a board that has the two slots already, `write_flash 0x10000 icharger-bridge-s3-usb.bin` updates it over USB. Do not
write the update file there.

## Website control over network
From firmware 0.4, the web editor can use the charger through the bridge, by its IP address: everything it does over USB,
starting a charge and writing memories and the charger setup included. Switch on "Let the website use the charger over
your network" on the setup page (off at first), then press **Connect over network** on the editor with the address, user
`admin` and the page's password. **Not tried on a board yet.**

- It needs Chrome or Edge on the same network. The editor is an `https` page, and the browser asks once before it lets it
  reach a device on your network. Firefox and Safari do not allow it.
- The password and everything else cross your network unencrypted. Never forward the bridge's port to the internet.
- If the network drops while a channel runs, the page cannot stop it.
- One browser at a time: a new sign-in takes over, unless the other one wrote something in the last five seconds.
- MQTT goes on. For five seconds after the editor wrote something, the bridge does not poll, read memories or take
  `cmd/stop` and `cmd/clear`, so that nothing comes between the editor's steps.
- An update of the firmware is refused while the editor is connected and in use.

The bridge does not decide anything itself: it passes the editor's USB reports on, and only reads and writes to the
registers the editor uses (`chg_relay()` in `main/core/charger.c`). The protocol is at the top of `main/api.c`.

## Bluetooth
From firmware 0.6.1 the web editor can also use the charger through the bridge over Bluetooth Low Energy, with no network
at all. It does not need website control over network. On the setup page, open **Bluetooth**, switch it on, give a PIN of six digits and restart. The **Bluetooth name** is what the phone lists; left empty, it is the device name. On the editor, press
**Connect over Bluetooth** and give the page's password; the phone or computer asks for the PIN the first time.
**Experimental.**

- It needs Chrome or Edge on Android, Windows, macOS or ChromeOS, not an iPhone or iPad. The editor itself opens
  without internet once it has been visited or installed.
- The link is paired with the PIN (LE Secure Connections) before anything is sent, so the password and the reports are
  encrypted. After three pairings in a row without success the bridge stops advertising for a while, longer each time.
- Changing the PIN forgets the paired devices. Remove the bridge from the device's Bluetooth settings too.
- One browser at a time, over Bluetooth or the network. If the link drops during a charge, the charger goes on.
- A bridge used only over Bluetooth needs no Wi-Fi settings. Its setup page then stays on its own network,
  `icharger-bridge-xxxx`,
  with the [password of the setup page](#away-from-your-wi-fi).
- Bluetooth shares the radio with Wi-Fi, so with it on, the website over the network answers a little more slowly.

The protocol is at the top of `main/ble.c`.

## Reading the memories
Reading selects each memory on the charger in turn. That most likely froze one DX8 whose screen was in use, so it happens
only when you ask: a short press of **BOOT**, or the button on the page. Both channels must be ready (an S6 has one), and
reading stops when one is started. The memory that was selected is then not selected again, so check which one the charger shows.
`setup`, `memories` and `memory/SLOT` are sent only when they differ from what the bridge sent before, so the first read
after a restart sends them all, and a later one only what changed. Each read ends with `memories_read` on `events`.
"Also read the memories when a charger is plugged in" on the page makes it automatic.

When a channel cannot be read five times in a row, every channel is told as `offline`.

## Capture for a new charger model
To add a model the editor does not know, such as a 406 Duo or 4010 Duo, someone who has one can use the bridge to record
what it answers. No Wi-Fi settings and no MQTT server are needed:

1. Flash the `-full.bin` file (see [Flashing](#flashing)) and wire and power the board as under [Wiring](#wiring-esp32-s3-super-mini).
2. Disconnect all batteries, leave the charger on its main screen and connect it to the board.
3. Join the Wi-Fi `icharger-bridge-xxxx` (password `icharger-setup`) with a phone or computer and open <http://192.168.4.1>.
4. Open **New charger model** and press **Save a capture file**. Do not touch the charger until the file has arrived.
5. Send that file to whoever adds the model.

The file is the same as the one the [capture page](https://configmycharger.app/capture.html) saves: model, versions,
channel registers, charger setup and the memories with their names, without the serial number. The only write is the
memory selection, which is put back. **Not tried on a board or on a Duo yet.**

## Topics
All under your prefix (default `icharger`). Channels are `ch/1` and `ch/2`.

| Topic | Retained | Content |
|---|---|---|
| `status` | yes | `online` or `offline` (set by the server when the bridge is gone; the bridge also says it before new MQTT settings) |
| `bridge` | yes | firmware version, address, signal, uptime, free memory; every 30 s |
| `charger` | yes | `connected`, `responding`, `model`, `firmware` |
| `ch/N/state` | yes | `ready`, `starting`, `charging`, `discharging`, `balancing`, `busy`, `question`, `error`, `stopped`, `finished`, `not_running`, `offline` |
| `ch/N/alert` | yes | `{"active":false}`, or `type` `error` (`code`, `text`), `question` (`number`, `text`), `finished` (`capacity_mAh`, `time_s`) or `connection_lost` |
| `ch/N/live` | no | `control_status` and `control` (see below), current, voltages, power, mAh, time, temperatures, cells, resistance, balancing; every 2 s |
| `events` | no | every change of state and of the connection, and the result of reading memories |
| `setup` | yes | charger settings, read with the memories |
| `memories` | yes | the list: `slot`, `position`, `name`, `type` |
| `memory/SLOT` | yes | one memory with all its settings; emptied when the slot is free |

`control_status` is the number of what limits the channel, and `control` its name on the charger's screen: `O.CV` 1,
`B.CV` 2, `O.CC` 3, `C.CP` 4, `C.TP` 5, `I.CV` 6, `I.CC` 7, `I.CP` 8, `O.AP` 9, `O.BV` 10, `O.BC` 11, `O.PC` 12 (2, 3 and 4
read off a charger, the rest from the order of the table in the DX8 manual, which the owner takes as right). `control` is `null` for 0, for a higher number and when nothing runs.

The `text` of an error is the DX8 manual's message for the code's high byte (1280 is number 5, `Low battery voltage`).
Only that one has been seen; a number the manual does not list comes without `text`.

`live` and `events` carry `time`, in milliseconds since 1970, once the clock has been set from the time server. Until
then they have none.

Under **Status**, the setup page shows **Time**: synced, or not synced with the reason (the time server has not answered
since the start, or not for over 3 hours, or there is no Wi-Fi). Reload the page to look again.

Events that happen while the server cannot be reached are kept (the last 32) and sent afterwards.

**For monitoring:** alert on `ch/+/alert` with `active` true, and also on `status` being `offline` or `charger` having
`responding` false: silence otherwise looks like all is well.

## Commands
Switch on "Take commands from MQTT" on the setup page (off at first). Then publish to `PREFIX/cmd/NAME`:

| Topic | Payload | What it does |
|---|---|---|
| `cmd/stop` | `1` or `2` | stops that channel; a channel that is stopped already is left as it is |
| `cmd/clear` | `1` or `2` | makes a stopped, finished or failed channel ready again; refused while it runs |
| `cmd/read_memories` | anything | reads the setup and the memories again; both channels must be ready |
| `cmd/interval` | `1` to `60` | seconds between live values, kept after a restart |
| `cmd/restart` | anything | restarts the bridge |

For example `mosquitto_pub -t icharger/cmd/stop -m 1`. Do not set the retain flag: a command that was stored on the
server is ignored. A command sent while the bridge is offline is lost. Each one is answered on `events`:

    {"type":"command","command":"stop","channel":1,"ok":true,"time":1798662171871}
    {"type":"command","command":"clear","channel":1,"ok":false,"message":"The channel is running, so nothing was cleared","time":1798662171871}

`stop` and `clear` work on a DX8, DX12 or DX6 with firmware 1.19 or newer, and on an S6 with firmware 2.13 or newer. The
web editor's Stop was tried on a DX8 and DX12 with 1.19; on an S6 and a DX6 it has not been tried. From the
bridge they have only been run against the fake charger, so try them first with a small pack and stay at the charger.
There is no way to start a charge over MQTT.

**Anyone who can publish to your MQTT server can send these.** Give the server a user and a password.

## Messages
Examples from the code run against the fake charger, not from a real one. `time` (ms since 1970) is on `live` and `events`
once the clock is set.

### `ch/N/live`

```json
{"state":"charging","status":7,"error":0,"question":0,"control_status":3,"control":"O.CC",
 "current_A":2.50,"output_V":11.736,"input_V":24.100,"power_W":29.34,"capacity_mAh":412,"time_s":57,
 "internal_C":29.4,"external_C":0.0,"balancing":false,"cycles":0,"pack_mOhm":0.0,"line_mOhm":0.0,
 "cells":3,"cells_V":[3.912,3.908,3.916],"cells_mOhm":[2.1,2.2,2.3],"time":1798186200123}
```

| Field | Meaning |
|---|---|
| `state`, `status` | the word (as on `ch/N/state`) and the charger's run status number |
| `error` | the error code while the status is 41, else 0 |
| `question` | the number of the question that waits on the screen, else 0 |
| `control_status`, `control` | what limits the channel: number and name |
| `current_A` | negative while discharging |
| `output_V`, `input_V`, `power_W` | power is negative while discharging |
| `capacity_mAh`, `time_s`, `cycles` | of the run; they stay after it until the next one. The capacity can be negative |
| `internal_C`, `external_C` | temperatures of the charger and of the probe |
| `balancing` | true when any cell is balancing |
| `pack_mOhm`, `line_mOhm`, `cells_mOhm` | internal resistance; 0 where not measured |
| `cells` | number of cells read on the balance port; 0 without a balance lead |
| `cells_V` | their voltages |

### `ch/N/state` and `ch/N/alert`
`state` is the bare word, such as `charging`. `alert` is one of:

```json
{"active":false}
{"active":true,"type":"finished","capacity_mAh":412,"time_s":57}
{"active":true,"type":"error","code":1280,"text":"Low battery voltage"}
{"active":true,"type":"question","number":18,"text":"Check cells. …"}
{"active":true,"type":"connection_lost","text":"The charger stopped answering while this channel was in use"}
```

### `events`

```json
{"type":"state","channel":1,"from":"ready","to":"charging","status":7,"capacity_mAh":412,"time_s":57,"time":1798186200123}
```

A change to `error` also has `error` (the code) and `text`; a change to `question` has `question`. The other types are
`charger_connected`, `charger_disconnected`, `no_answer`, `answering_again`, `memories_read` and `memories_failed`;
`no_answer` and `memories_failed` carry a `message`.

### `bridge` and `charger`

```json
{"version":"0.1","ip":"192.168.1.50","rssi":-58,"uptime_s":3600,"free_heap":180000,"restart_reason":1}
{"connected":true,"responding":true,"model":"DX8","id":166,"firmware":"1.19","memoriesSupported":true}
```

`charger` has only `connected` and `responding` while none is plugged in.

### `setup`, `memories` and `memory/SLOT`

```json
{"settings":{"temp_unit":"Celsius","temp_shut_down_C":80.0,"fan_off_delay_min":2,"key_tone":"On","…":"…"}}
[{"slot":1,"position":0,"name":"LiPo_test","type":"LiPo","builtIn":false}]
{"slot":1,"position":0,"name":"LiPo_test","type":"LiPo","builtIn":false,
 "settings":{"cells":"3S","capacity_mAh":5600,"charge_current_A":8.90,"charge_mode":"Normal Balance","full_charge_mV":4200,"…":"…"}}
```

The names under `settings` depend on the charger and the battery type. They are the ones in `src/core/system.ts` and
`src/core/fields.ts`.

## Code
`main/core` holds what is read, captured, published and passed on, in plain C; `tests/esp32.test.ts` runs it on a computer against the web
editor's fake charger. `main/core/fields_gen.h` is generated from `src/core`: run `npm run esp32:fields` after changing
a setting there (the tests check it). The rest of `main` is Wi-Fi, MQTT, USB and the setup page.
