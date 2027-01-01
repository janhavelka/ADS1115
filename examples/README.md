# Examples

| Folder | What it does |
| --- | --- |
| `01_basic_bringup_cli/` | Diagnostic console on Arduino |
| `esp_idf/basic/` | The same console on ESP-IDF |
| `02_owner_safe_poll/` | Arduino: one task owns the bus and reads a channel every second |
| `common/` | Sources of the console and the I2C callbacks for both frameworks |
| `common/testkit/` | Shared console and I2C bus, a copy that is never edited here |

SDA is GPIO 8, SCL is GPIO 9 and ALERT/RDY is not connected. `common/BoardConfig.h`
changes that. Both I2C lines need pull-ups.

The examples start with the chip at 0x48, ADDR at GND. For another address set the
build define `ADS1115_I2C_ADDRESS`, for example `-DADS1115_I2C_ADDRESS=0x49`. With
PlatformIO it stands in `build_flags`, for ESP-IDF in the environment variable
`EXTRA_CPPFLAGS`.

## Start the console

```bash
python -m platformio run -e esp32s3dev -t upload -t monitor
idf.py -C examples/esp_idf/basic set-target esp32s3 build flash monitor
```

Both work with ESP32-S3 (USB Serial/JTAG) and ESP32-S2 (USB CDC). Use
`esp32s2dev` or `esp32s2` for the S2.

The start frees the bus and writes the default settings: input AIN0, range
2.048 V, 128 SPS, single conversions, ALERT/RDY off. It does not wait for a
terminal, so press Enter if you see no prompt.

## A first session

```text
> version
> config
> read
> ch 2
> gain 1
> read 10
> stress 1000
> selftest
```

`help` lists all commands, `help measure` one group and `help read` one command.
Commands are lower case, numbers are decimal or `0x`. `cancel` stops a command
that runs. The list is also in the [README](../README.md#console-commands).

- `config` reads all settings from the chip. `settings` shows what the driver
  remembers. After `wreg` or a restart of the chip they differ until `recover`.
- `recover`, `own recover` and `own apply` write the last wanted settings, so
  ALERT/RDY can be on again afterwards, also if a `wreg` had switched it off.
- `read 10` and `stress 1000` go on after a lost transfer. Any other error ends
  them, and they never write other settings.
- `ready` says `failed` if the regular work in the loop met an error while it
  waited for the conversion. `status` shows that error.
- `BUSY` means that another command runs. `DRIVER_BUSY` is the `BUSY` of the driver:
  a conversion still runs, or its end is not known and `recover` helps.
- `addr 0x49` only selects the address. `init` then starts the driver there.
- `selftest` tries all kinds of calls, writes the old settings back, reads them
  again and says `restored=yes`. ALERT/RDY is off meanwhile. After `wreg` or
  `own read` it asks for `recover` first.
- `probe` sees that a device answers. The ADS1115 has no identity register.

## Commands that ask first

ALERT/RDY can switch something on your board. So the `comp` commands that turn it
on or change when it switches, and the raw writes, need `confirm`:

```text
> comp th -1000 1000 confirm
> comp queue 1 confirm
> comp
> comp disable
```

`comp disable` never asks, ends a running command and works in every state, also
after a raw write. If the driver is not started, it only changes the queue bits of
the ADS1115 that has answered last, and shows its address. `busreset`, `busrecover`
and `alert` ask too, because other devices on the bus take part.

## The owner style by hand

The `own` commands start an operation that moves on only with `own poll`, so
every step can be watched, and stopped with `cancel`:

```text
> own read 2
> own poll 1
> own
> own poll 3
> own poll 3
```

After `own bind` the driver has no clock (`own` shows it), so `read` and `stress` want
`init` first.
