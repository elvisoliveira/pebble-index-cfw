# Pebble Index 01 CFW

A minimal alternative firmware for the **Pebble Index 01** smart ring (Renesas DA14535 Bluetooth LE SoC).

> ⚠️ Unofficial, experimental firmware. Not affiliated with Pebble or Core Devices. Flashing it is at your own risk: it is recoverable, not unbrickable, and it has no Bluetooth security — anyone in range can fetch the last recording or reset the ring into failsafe.

## What it does

- Advertises over BLE as **`Pebble Index CFW`**, with a click counter any BLE scanner can read.
- Sleeps with the radio off and wakes on the button for a short advertising burst.
- **Records audio** while the button is held (up to 6.1 s) and hands the clip to a phone over BLE.
- Blinks its RGB LED to acknowledge a click, while recording, and while sending a clip.
- Drops the ring back to its **failsafe** image on five quick clicks or a BLE command. It never touches the failsafe itself.

## Building

Requires the `arm-none-eabi` GCC toolchain and the Renesas **SDK 6.0.22.1401**. The SDK is proprietary and cannot be redistributed, so download it from Renesas yourself.

```sh
./build-linux.sh <GCC_TOOLCHAIN_PATH> <DIALOG_SDK_PATH>
```

Output: `build/DA14531_App.bin` (and `.hex`). For the DA14535 development kit, build with `-DKIT_DEFS=TARGET_KIT`.

## Flashing

Use the companion app, [**pebble-index-flasher**](https://github.com/elvisoliveira/pebble-index-flasher). It bundles the latest release of this firmware and works offline.

## Documentation

The [wiki](https://github.com/elvisoliveira/pebble-index-cfw/wiki) covers the ring's hardware, how it boots, security, whether it can brick, and the development kit.

## License

MIT, see [`LICENSE`](LICENSE). Based on [stawiski/da14531-cmake-template](https://github.com/stawiski/da14531-cmake-template). The Renesas DA145xx SDK is proprietary and used under its own license. Two linker scripts under `gcc/` (`mem_DA14531.lds`, `ldscript_DA14531.lds.S`) are Dialog's, carried over from that template and lightly adapted; they keep their original copyright notice and are not covered by the MIT license.
