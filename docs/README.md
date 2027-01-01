# OPT4001 documentation

Start with the [installation and Arduino example](../README.md) or go straight
to the [public API](../include/OPT4001/OPT4001.h).

## Integration

- [Driver contracts](integration/driver-contracts.md) covers lifecycle, health,
  clock ownership, fresh reads, FIFO consistency, recovery and CRC handling.
- [ESP-IDF integration](integration/esp-idf.md) covers component registration,
  the example transport, error mapping and the target builds.
- [Examples and console](../examples/README.md) covers pins, build defines, the
  start of the console and a first session.
- [Implementation assumptions](../ASSUMPTIONS.md) explains package selection,
  interrupt handling, optical compensation and the limits of auto-range helpers.

## Validation

- [Hardware validation procedure](validation/hardware-validation-procedure.md)
  covers the run of the hardware test runner, its bench file and the tests that
  need a person, light or instruments.
- [Release checklist](validation/release-checklist.md) covers local checks,
  packaging, CI and tag verification.

## Device references

The [OPT4001 datasheet notes](reference/OPT4001_datasheet.md) summarize
TI SBOS993A and call out discrepancies between its tables. Check the relevant
figure or table in the matching PDF before making hardware decisions.
The repository keeps the original PDFs in `docs/reference/`. PlatformIO
packages exclude them.

Three TI application notes provide design context.

- [Light detection](reference/AN_light_detection.md)
- [Speed and resolution](reference/AN_high_speed_resolution.md)
- [PicoStar package and board layout](reference/AN_picostar_package.md)

## API documentation

Run `doxygen Doxyfile` from the repository root to generate the HTML reference
under `docs/doxygen/`. The generated files stay local.
