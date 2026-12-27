# ADS1115 modes, interrupts, status, and faults

## Conversion modes

Source: ADS111x datasheet Rev. E, p. 18.

| Mode | Config | Behavior |
| --- | --- | --- |
| Single-shot / power-down | `MODE=1` | Default. Device powers down after a conversion. Write `OS=1` to start one conversion. |
| Continuous | `MODE=0` | The current conversion finishes with its original settings. The next conversion uses the new configuration. |

## Status polling

`OS` in the Config register is both a start bit and a status bit:

- Write `OS=1` to start a single conversion when the device is powered down.
- Read `OS=0` while a conversion is active.
- Read `OS=1` when the device is not converting.

Source: ADS111x datasheet Rev. E, p. 25.

## Comparator and ALERT/RDY

ADS1114 and ADS1115 include a programmable digital comparator. ADS1113 does not.

| Field | Function |
| --- | --- |
| `COMP_MODE` | Traditional comparator or window comparator. |
| `COMP_POL` | Active-low or active-high output. |
| `COMP_LAT` | Nonlatching or latching behavior. |
| `COMP_QUE` | Number of successive threshold events before assertion, or disabled. |
| `Lo_thresh`, `Hi_thresh` | Signed threshold values in conversion-code format. |

The ALERT/RDY pin can also be configured for conversion-ready signaling by
setting Hi_thresh MSB to 1 and Lo_thresh MSB to 0. In continuous mode each
conversion produces a pulse of about 8 µs. Use external edge capture to count
individual completions. OS indicates ongoing activity and cannot distinguish
successive samples. The driver's continuous readiness check uses elapsed time.
Ready signaling also requires `COMP_QUE` to be enabled; `COMP_QUE=11b`
disables the output. `COMP_POL` controls active-low versus active-high
ready-pulse polarity, and the open-drain pin needs a pullup. `COMP_MODE` and
`COMP_LAT` do not affect conversion-ready behavior.

See TI SBAS444E §§7.3.8, 7.4.2.2 and Table 8-3.

## Clear behavior

- In latching comparator mode, the asserted ALERT/RDY pin remains latched until conversion data are read or a successful SMBus alert response clears the asserting device.
- In nonlatching mode, the output clears when conversions are back within the selected threshold behavior.
- Default `COMP_QUE=11b` disables the comparator and leaves ALERT/RDY high impedance.
