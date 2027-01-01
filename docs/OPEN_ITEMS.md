# Open Validation Items

This page lists evidence that is still needed before making broader hardware or
product claims. Completed code work belongs in [`../CHANGELOG.md`](../CHANGELOG.md);
newly discovered core defects should be tracked as actionable repository issues
rather than hardware evidence.

## Hardware and integration evidence

- [ ] Make a full run of `tools/run_ads1115_hil.py` on ESP32-S3 and ESP32-S2 with
  Arduino-ESP32 `3.3.11` (pioarduino `55.03.311`) and with ESP-IDF, with known
  voltages at all inputs and a long soak. Until now the runner has only met the model
  of the chip. The SMBus alert response is new and has never been tried on a chip.
- [ ] Validate final-board address straps, supply, pull-ups, bus speed, analog
  source impedance, protection, input limits, accuracy, saturation,
  disconnection, and calibration for every supported production profile.
- [ ] Validate fault and recovery behavior on target hardware: contention,
  unplug/replug, stuck bus, reset/brownout, delayed or ambiguous transfers,
  cancellation reconciliation, and profile replay.
- [ ] Validate shared-bus fairness, deadlines, cancellation, and the final task
  workload at production cadence, including a reviewable endurance run.
- [ ] Run native ESP-IDF hardware validation on every ESP32-S2/S3 target
  claimed by a release.
- [ ] If a production profile enables comparator or ALERT/RDY, capture its
  electrical and timing matrix. This is not a gate for profiles that keep the
  feature disabled.

Use [`ADS1115_HARDWARE_VALIDATION_PLAN.md`](ADS1115_HARDWARE_VALIDATION_PLAN.md)
and [`ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md`](ADS1115_HARDWARE_VALIDATION_RESULTS_TEMPLATE.md);
the plan owns the evidence-retention rule.

When an item is completed, remove it from this page. Record durable behavior or
compatibility changes in `CHANGELOG.md`; do not accumulate completed work here.
