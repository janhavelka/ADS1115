# ADS1115 Documentation

Start with the driver guide for integration and the validation plan for board
qualification. The open items list tracks outstanding hardware evidence.

## Current documents

| Document | Purpose |
| --- | --- |
| [`../README.md`](../README.md) | User guide, owner-safe API contract, examples, and reproducible checks. |
| [`OPEN_ITEMS.md`](OPEN_ITEMS.md) | Outstanding hardware and integration evidence only. |
| [`IDF_PORT.md`](IDF_PORT.md) | ESP-IDF adapter ownership, timeout, and error-mapping contract. |
| [`ADS1115_HARDWARE_VALIDATION_PLAN.md`](ADS1115_HARDWARE_VALIDATION_PLAN.md) | Procedure for physical validation: the hardware test runner, its bench file, and the evidence-retention rule. |
| [`ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md`](ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md) | Dated hardware-result template. |
| [`../CHANGELOG.md`](../CHANGELOG.md) | Release history and migration notes. |

## API reference

Run `doxygen Doxyfile` from the repository root. Undocumented public members,
missing parameter/return contracts, malformed comments, and unresolved
references fail the build. Generated HTML is written to ignored
`docs/doxygen/html/`; the authoritative source remains in the public headers
and current Markdown files.

## Datasheet and historical evidence

[`reference/`](reference/) contains the TI ADS111x Rev. E datasheet, its full
PDF-derived Markdown transcript, and curated topic transcripts in
`extracted-md/`. Use the PDF for device specifications and dated measurements
for board-specific claims.

The [branch review](https://github.com/janhavelka/ADS1115/blob/b0346927f9fe95607315974a1753869307d82961/docs/RETAINED_BRANCH_AUDIT.md)
and [readiness audit](https://github.com/janhavelka/ADS1115/blob/b0346927f9fe95607315974a1753869307d82961/docs/functional-audit-2026-12-25.md)
are preserved at the reviewed source revision. Both readiness defects were
fixed after v2.0.2. See the [changelog](../CHANGELOG.md) for the corrections.
