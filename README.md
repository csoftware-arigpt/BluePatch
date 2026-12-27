# BluePatch

**Bluetooth settings and permanent absolute-volume fix for the FiiO Snowsky Disc.**

BluePatch is a third-party Bluetooth settings app for the stock player. It fixes the stock Bluetooth **absolute volume** problem: when absolute volume is off, the Disc only attenuates the PCM in software, so turning the player up does not make the headphones louder. BluePatch clears BlueALSA's `SoftVolume` flag so player volume is forwarded to the headphones over AVRCP (BlueZ `MediaTransport1.Volume`).

The fix is saved permanently in BlueALSA's per-device state, so it keeps working after you close BluePatch, reconnect the headphones, reboot the player or use the stock player — until you switch the fix off in BluePatch.

> **Firmware:** verified on **stock firmware 2.73**. BluePatch installs through `app.json` as a regular third-party app. Other firmware versions are not supported.

- Community / updates: **[fiiomods.t.me](https://t.me/fiiomods)**
- Downloads: **[Releases](../../releases)** (installer ZIP attached to each release)

## Screenshot

<p align="center">
  <img src="screenshots/bluepatch.jpg" width="360" alt="BluePatch on FiiO Snowsky Disc (stock firmware 2.73)">
</p>

## Features

- **Absolute volume fix** — global toggle, **on by default**. When on, BluePatch sets BlueALSA `org.bluealsa.PCM1.SoftVolume` to `false` for connected A2DP headphones, refreshes the PCM volume so the headphones receive the correct level immediately, and saves the setting to BlueALSA's state file for that device.
- **Permanent until disabled** — the fix is stored per device in `/usr/data/fiio/bluealsa/lib/bluealsa/<MAC>` and reloaded by BlueALSA on every headphone connection. It survives closing BluePatch, stock-player restarts, disconnects/reconnects and full reboots. Switching the toggle **off** restores `SoftVolume=true` on connected device and saved state; switching it **on** re-applies the fix globally.
- **Bluetooth device management** — lists connected, paired and discovered devices; tap an unpaired device to pair, trust and connect it; tap a paired device to open its details.
- **Device details** — name, address, connection state, codec and sampling, absolute-volume status, headphones volume slider (0…120, sent to the stock player), **Connect / Disconnect** and **Forget device** (two taps to confirm; also removes the device from `/usr/data/bluetooth.db`).
- **Scan** — starts/stops Bluetooth discovery manually, auto-stops after 30 seconds; shows signal strength while scanning.
- **Built-in colour themes** and hardware volume key support (Volume keys adjust the player volume, POWER exits).
- On exit BluePatch stops the Bluetooth daemons cleanly (so BlueALSA saves its state), leaves Bluetooth enabled in `sysconfig.db` and lets the stock player come back with the fix already active.

## How the fix works

Stock `mq_player` starts `bluealsa` without `--a2dp-volume`, so the A2DP source PCM is created with `SoftVolume=true`. Writing `org.bluealsa.PCM1.Volume` then only scales the PCM in software and never sends an AVRCP volume update to the headphones.

When the fix is enabled BluePatch:

1. Sends `org.freedesktop.DBus.Properties.Set` for `SoftVolume = false` to the connected `org.bluealsa.PCM1` object (`…/a2dpsrc/sink`).
2. Re-sends the current PCM `Volume` so BlueALSA pushes the level to `org.bluez.MediaTransport1.Volume` (AVRCP absolute volume on the headphones).
3. Updates `SoftVolume=false` in BlueALSA's state file for the device, so stock BlueALSA loads the patched state on every later connection and after reboot. The global toggle is stored in `/tmp/sdcard/BluePatch/settings.cfg` (`fix=1`/`fix=0`).

BluePatch launches the stock `/usr/bin/mq_player` as a child process so the stock Bluetooth stack (Bluetooth controller firmware, `bluetoothd`, `bluealsa`, `bt-agent`) is brought up exactly as on stock firmware. BluePatch does not replace any system binaries.

## Install (stock firmware 2.73)

1. Download the latest `BluePatch-<version>-installer.zip` from **Releases**.
2. Unpack the ZIP into the **root of the TF/SD card**. You should get:
   `apps/bluepatch/app.json` (with `bluepatch`, `icon.png`, fonts and libraries next to it).
3. On the Disc open **Files → apps/bluepatch/ → tap `app.json` → Install**.
4. Go back to the home screen, swipe to **BluePatch** and open it.

To exit the app tap **EXIT** or long-press **POWER** (`long_press_exit`).

## Usage

- **Absolute volume** card on the main screen: tap the card or toggle to switch the fix **On / Off**. The status line shows whether the connected headphones are fixed.
- **Device list**: connected devices first, then paired, then discovered devices by signal strength. Tap a paired device to open its page; tap a discovered device to pair it.
- **Device page**: drag the **Headphone volume** slider (0–120) to set player volume and send it to the headphones; use **Connect / Disconnect**; **Tap again to forget** deletes the pairing and its database row.
- **Scan / Stop** starts discovery; it stops automatically after 30 s.
- **Theme** opens the colour theme picker; **Exit** quits BluePatch and returns to the stock player.
- Hardware **VOLUME** keys change player volume; **POWER** exits, long-press **POWER** exits.

## Data folders

- App settings and theme: `/tmp/sdcard/BluePatch/settings.cfg`, `/tmp/sdcard/BluePatch/theme.cfg`.
- BlueALSA per-device state (including `SoftVolume`): `/usr/data/fiio/bluealsa/lib/bluealsa/<MAC>`.
- Stock databases touched: `/usr/data/fiio/db/sysconfig.db` (`BT_STATUS` left enabled on exit), `/usr/data/bluetooth.db` (`bt_devices` row removed on Forget).
- Diagnostics log: `/tmp/bluepatch.log`.

## Build from source

Requirements:

- Linux with the bundled Snowsky Disc SDK cross toolchain (used automatically), or
- macOS / Linux with `clang` and `ld.lld` (used automatically when the SDK gcc wrapper cannot run).
- `libdbus-1` development headers at build time (`pkg-config dbus-1`, or `/opt/local/include/dbus-1.0` + `/opt/local/lib/dbus-1.0/include` on macOS/MacPorts). The device ships `libdbus-1.so.3`; the build uses a link-time stub only.

```sh
git clone --depth 1 https://github.com/GoldMinerFangFish/snowsky_disc_third_party_application sdk
make SDK=sdk package installer VERSION=1.0.0
```

On macOS with MacPorts clang/lld:

```sh
make SDK=sdk \
  CLANG=/opt/local/libexec/llvm-20/bin/clang \
  LLD=/opt/local/libexec/llvm-20/bin/ld.lld \
  package installer VERSION=1.0.0
```

Outputs:

- `build/bluepatch` — MIPS32r2 hard-float executable
- `dist/apps/bluepatch/` — ready-to-install app directory
- `dist/BluePatch-1.0.0-installer.zip` — installer ZIP attached to releases

Builds are produced manually; no CI workflow is included.

## Project layout

```
src/            app source (Bluetooth D-Bus backend, stock mq_player bridge, UI, graphics, input, themes)
third_party/    stb headers and DejaVu fonts (with their licenses)
assets/         app.json and icon for the packaged app
scripts/        icon generator and link-time libdbus-1 / sqlite stubs
screenshots/    screenshot shown above
```

## License

**CC BY-NC-SA 4.0** — open source, non-commercial, share-alike.

You may use, study, modify and redistribute this project, but **you may not sell it or use it commercially**, and derivative works must be distributed under the same license with attribution. See [LICENSE](LICENSE).

Third-party components (DejaVu fonts, stb headers, Snowsky Disc SDK runtime library) remain under their own licenses; see `third_party/licenses/DejaVu.txt` and the SDK repository.

## Keywords

FiiO Snowsky Disc, Snowsky Disc, Snowsky, FiiO, FiiO Snowsky, Bluetooth, absolute volume, AVRCP, BlueALSA, BlueZ, Bluetooth settings, audio, stock firmware 2.73, firmware 2.73, third-party app, FiiO app, Snowsky Disc apps, installer ZIP, MIPS32, embedded, Ingenic X2000.

## Links

- Telegram: **[fiiomods.t.me](https://t.me/fiiomods)**
- Snowsky Disc third-party SDK: [GoldMinerFangFish/snowsky_disc_third_party_application](https://github.com/GoldMinerFangFish/snowsky_disc_third_party_application)
