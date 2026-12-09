---
layout: page
title: sndfile-channel-check
---

# Channel orientation audit

`sndfile-channel-check` scans stereo material for two different wiring defects:

- **Polarity reversal**: one channel is the sign-inverted version of the other.
  For lossless PCM/float files the detector first checks the exact invariant
  `right == -left`; strongly compressed material can also be confirmed from an
  ultra-high negative Pearson correlation and a very small anti-phase residual.
- **Left/right swap**: the two decoded channels have exchanged positions. A
  swap cannot be proved from an arbitrary stereo file alone because swapping
  `(L, R)` produces the mirror image and every symmetric statistic is unchanged.
  The tool therefore confirms a swap only when a known-correct reference file
  gives a decisive forward or swapped channel mapping.

When the evidence is not decisive, the result is `INCONCLUSIVE` instead of a
guess. This keeps confirmed false positives at zero for ordinary stereo
material. Use a reference recording or a fixed L/R calibration signal for
batch jobs where physical cabling order must be checked.

## Usage

```sh
sndfile-channel-check field-recording.wav batch/*.wav

sndfile-channel-check --json --reference known-good.wav take-001.wav take-002.wav

sndfile-channel-check --csv batch/*.wav > channel-report.csv
```

The tool decodes files through libsndfile, so every major format and subtype
supported by the build is handled after decoding. Format-specific header
parsing is not duplicated in the detector.

## Output and exit codes

The default text report prints the selected channel indices, scanned frame
count, RMS and balance, L/R correlation, exact sign-inversion ratio, anti
residual, verdict, Chinese conclusion and machine-readable reason.

`--json` emits one JSON object per input file as JSON Lines. `--csv` emits a
header followed by one row per file. The stable verdict identifiers are:

- `OK`: reference mapping matches.
- `POLARITY_REVERSED`: a polarity defect is confirmed.
- `CHANNEL_SWAPPED`: a channel swap is confirmed by a reference mapping.
- `SILENT`: both selected channels are below the silence threshold.
- `NOT_STEREO`: the file has fewer than two channels.
- `INCONCLUSIVE`: the available evidence does not support a confirmed defect.
- `ERROR`: the file could not be opened or decoded.

Exit status is `0` when no confirmed reversal was found, `1` for usage or
decode errors, and `2` when at least one confirmed polarity or swap defect was
found. `--strict-review` adds exit status `3` when a file is inconclusive,
silent, or not stereo.

## Cost control

The default scan uses one bounded decode pass and adaptive uniform sampling for
long files; short files are scanned completely. The statistical accumulators
use raw moments with no per-sample division or heap allocation in the sample
loop. `--stride 1` forces exhaustive frame evaluation when needed.

The `channel_audit_bench` CTest target compares the same libsndfile decode
pass with the complete audit path over a generated 5,000,000-frame stereo WAV.
It uses best-of-11 CPU measurements and fails if the best audit/read ratio is
above `1.05`. A Release build on the development machine reported a ratio near
`1.03` or lower.

## Tests

- `channel_audit_test` covers exact polarity detection across 13 built-in
  WAV/W64/AIFF/AU/CAF/VOC/IRCAM/NIST cases, reference `OK` and `SWAPPED`
  decisions, the no-reference symmetric-swap abstention, silence, and mono.
- `channel_audit_cli_py` exercises the installed/build CLI through text,
  JSON Lines, CSV, strict-review, batch, version, and missing-file paths.
- `channel_audit_bench` guards the added detection overhead.
