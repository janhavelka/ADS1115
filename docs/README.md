# ADS1115 Documentation

Only durable current contracts, open validation work, reusable procedures, and
the datasheet reference corpus belong here.

## Current documents

| Document | Purpose |
| --- | --- |
| [`../README.md`](../README.md) | User guide, owner-safe API contract, examples, and reproducible checks. |
| [`OPEN_ITEMS.md`](OPEN_ITEMS.md) | Outstanding hardware and integration evidence only. |
| [`functional-audit-2026-12-25.md`](https://github.com/janhavelka/ADS1115/blob/main/docs/functional-audit-2026-12-25.md) | Two confirmed readiness defects, affected calls and reproduction steps. |
| [`RETAINED_BRANCH_AUDIT.md`](https://github.com/janhavelka/ADS1115/blob/main/docs/RETAINED_BRANCH_AUDIT.md) | Retained branch inventory, semantic comparison, and retain/retire workflow. |
| [`IDF_PORT.md`](IDF_PORT.md) | ESP-IDF adapter ownership, timeout, and error-mapping contract. |
| [`ADS1115_HARDWARE_VALIDATION_PLAN.md`](ADS1115_HARDWARE_VALIDATION_PLAN.md) | Procedure for physical validation, including the evidence-retention rule. |
| [`ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md`](ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md) | Dated hardware-result template. |
| [`../CHANGELOG.md`](../CHANGELOG.md) | Release history and migration notes. |

## API reference

Run `doxygen Doxyfile` from the repository root. Undocumented public members,
missing parameter/return contracts, malformed comments, and unresolved
references fail the build. Generated HTML is written to ignored
`docs/doxygen/html/`; the authoritative source remains in the public headers
and current Markdown files.

## Protected reference material

[`reference/`](reference/) contains the TI ADS111x Rev. E datasheet, its full
PDF-derived Markdown transcript, and curated topic transcripts in
`extracted-md/`. The PDF is authoritative for every hardware behavior claim in
this repository.
