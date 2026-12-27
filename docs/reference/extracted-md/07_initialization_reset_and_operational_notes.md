# ADS1115 initialization, reset, and operational notes

## Reset and startup

On power-up, the ADS111x reset the Config register to defaults and enter power-down state. The device also responds to I2C general-call reset command `0x06`, which performs an internal reset.

Source: ADS111x datasheet Rev. E, pp. 18, 20.

## Practical single-shot read sequence

1. Select the 7-bit address from `ADDR` and establish idle before starting.
2. Build the Config word with desired `MUX`, `PGA`, `DR`, `MODE=1`, comparator settings, and `OS=1`.
3. Write pointer `01b` and the Config word.
4. Wait for the guarded conversion interval before polling Config. Check
   the writable fields and require `OS=1` within the operation deadline.
   The device takes about 25 µs to wake and clear OS (§7.4.2.1).
5. Write pointer `00b`.
6. Read the 16-bit Conversion register.
7. Convert signed code to volts with the selected LSB.

## Practical continuous-read sequence

1. Write Config with desired `MUX`, `PGA`, `DR`, and `MODE=0`.
2. After any change, allow the conversion in progress to finish with its
   original settings, then wait for a complete conversion at the final rate.
   Account for the ±10% data-rate tolerance (§§5.5, 7.4.2.2). For example,
   the driver guards an 8 to 860 SPS change for 140 + 3 ms.
3. Check `readConversionReady()` for freshness. Direct reads return the
   most recently completed conversion (§8.1.2), which may be unchanged.
   Use external ALERT/RDY edge capture if each completion matters (§7.3.8).

## Operational cautions

- Keep each input between GND and VDD regardless of PGA scaling (§5.3).
- Single-ended readings are nominally nonnegative. Offset can produce
  negative codes near zero (§7.5.4).
- ADS1115 input overdrive can affect conversions on other inputs; protect or clamp inputs if overdrive is possible.
- Wait about 50 us after VDD is stable before communicating with the device.

See TI SBAS444E §§9.1.2, 9.1.3 and 10.1.
