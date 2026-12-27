# ADS1115 variants and source caveats

## Family differences

See TI SBAS444E pp. 1, 3, 12, 25–27 and §9.1.2 on p. 29.

| Device | Inputs | PGA | Comparator / ALERT/RDY | Notes |
| --- | --- | --- | --- | --- |
| ADS1113 | One differential or one single-ended input | No; fixed +/-2.048 V FSR | No | Config register reserves MUX/PGA/comparator fields. |
| ADS1114 | One differential or one single-ended input | Yes | Yes | No MUX; AIN0/AIN1 only. |
| ADS1115 | Two differential or four single-ended measurements, via eight `MUX[2:0]` encodings | Yes | Yes | Full MUX support. Wiring AIN3 as a shared common for AIN0/AIN1/AIN2 offers no common-mode noise attenuation. |

## Datasheet facts used by this repo

| Topic | Datasheet fact |
| --- | --- |
| Primary target | ADS1115. |
| Register width | An 8-bit write-only pointer selects one of four 16-bit registers on ADS1115. |
| Byte order | Big-endian, MSB first. |
| Address range | `0x48` to `0x4B`. |
| Default Config | `0x8583`. |
| Clock stretching | ADS111x does not perform clock stretching and never pulls SCL low; other devices on the same bus still may. |

## Register map limits (§8.1 and Table 8-1)

| Topic | Constraint |
| --- | --- |
| A dedicated ADS1115 device-ID register | The ADS111x register map has no ID register. Presence checks must use I2C acknowledgement or sane register read/write behavior. |
| Read data from unlisted pointer values | Pointer bits are only `00b` through `11b`; bits 7:2 are write-only reserved and must be zero. |
