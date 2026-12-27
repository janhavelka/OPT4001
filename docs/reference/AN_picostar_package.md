# PicoStar package and board layout

TI's SBOA598 (June 2024, p. 2, `AN_picostar_package.pdf`) compares several
light-sensor packages. The OPT4001 comes in two variants. The DNP/QFN
comparison in that application note refers to a different device.

| OPT4001 property | PicoStar (YMN) | SOT-5X3 (DTS) |
| --- | --- | --- |
| Package size | 0.84 × 1.05 × 0.226 mm | 2.1 × 1.9 × 0.6 mm |
| Pins | 4 | 8 |
| Optical surface | Pin side | Opposite the pins |
| 7-bit I2C address | Fixed at `0x45` | `0x44`, `0x45` or `0x46` |
| INT | Absent | Configurable |
| Lux per ADC code | 312.5 µlx | 437.5 µlx |
| Nominal full scale at range 8 | 83,886 lx | 117,441 lx |

Use the [device datasheet](https://www.ti.com/lit/ds/symlink/opt4001.pdf), SBOS993A §§6, 7.3,
8.4 and 8.5.1.1, for electrical, optical and addressing limits. The recommended
junction temperature range for **both** variants is −40 to +85 °C.
An ACK or device ID at `0x45` cannot identify the package. Set
`Config::packageVariant` to match the fitted part so lux and thresholds use
the correct scale.

## Layout and firmware

- Align a board aperture with the PicoStar optical area. A thin flexible PCB
  gives a wider field of view. A rigid PCB with a cutout can restrict light
  collection. See SBOS993A §9.5.1, Figure 9-9.
- Leave the PicoStar INT hook disabled. The driver uses FLAGS or a changed
  sample counter for freshness on both packages.
- On a shared bus, avoid any other target at the same address. This includes
  a DTS part strapped for `0x45` alongside a PicoStar part.
