#!/usr/bin/env python3

import array
import csv
import io
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import wave


SR = 44100
FRAMES = SR


def write_wav(path, kind):
    samples = array.array("h")
    for index in range(FRAMES):
        time = index / float(SR)
        left = 0.30 * math.sin(2.0 * math.pi * 440.0 * time) + \
            0.08 * math.sin(2.0 * math.pi * 1320.0 * time)
        right = 0.24 * math.sin(2.0 * math.pi * 660.0 * time) + \
            0.06 * math.sin(2.0 * math.pi * 1980.0 * time)

        if kind in ("ref", "normal"):
            channel_left, channel_right = left, right
        elif kind == "swapped":
            channel_left, channel_right = right, left
        elif kind == "polarity":
            channel_left, channel_right = left, -left
        elif kind == "silent":
            channel_left = channel_right = 0.0
        else:
            raise ValueError(kind)

        samples.append(int(max(-1.0, min(1.0, channel_left)) * 32767))
        samples.append(int(max(-1.0, min(1.0, channel_right)) * 32767))

    with wave.open(str(path), "wb") as output:
        output.setnchannels(2)
        output.setsampwidth(2)
        output.setframerate(SR)
        output.writeframes(samples.tobytes())


def main():
    cli = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("SNDFILE_CHANNEL_CHECK")
    if not cli or not os.path.isfile(cli):
        print("Error: sndfile-channel-check executable not found: %r" % cli)
        return 1

    temporary = tempfile.mkdtemp(prefix="channel-audit-cli-")
    try:
        paths = {}
        for kind in ("ref", "normal", "swapped", "polarity", "silent"):
            paths[kind] = os.path.join(temporary, kind + ".wav")
            write_wav(paths[kind], kind)

        def run(arguments, expected_rc=0):
            result = subprocess.run(
                [cli] + arguments,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                check=False,
            )
            if result.returncode != expected_rc:
                print("Command failed: %s" % " ".join([cli] + arguments))
                print("expected rc=%s actual rc=%s" % (expected_rc, result.returncode))
                print("stdout:\n%s" % result.stdout)
                print("stderr:\n%s" % result.stderr)
                raise SystemExit(1)
            return result.stdout

        version = run(["--version"])
        if "sndfile-channel-check" not in version:
            print("Unexpected version output: %s" % version)
            return 1

        polarity_text = run([paths["polarity"]], expected_rc=2)
        if "POLARITY_REVERSED" not in polarity_text or "已证实反相" not in polarity_text:
            print("Polarity text report missing confirmed conclusion")
            return 1

        swapped_text = run([paths["swapped"]])
        if "Verdict       : INCONCLUSIVE" not in swapped_text:
            print("Content-only swap must remain inconclusive:\n%s" % swapped_text)
            return 1

        strict_text = run(["--strict-review", paths["swapped"]], expected_rc=3)
        if "INCONCLUSIVE" not in strict_text:
            print("Strict review did not report inconclusive swap")
            return 1

        swapped_json = run([
            "--json", "--reference", paths["ref"], paths["swapped"],
        ], expected_rc=2)
        report = json.loads(swapped_json.strip())
        if report["verdict"] != "CHANNEL_SWAPPED" or report["defect_mask"] != 2:
            print("Unexpected swapped JSON report: %s" % report)
            return 1
        if report["reference_abs_swapped"] < 0.999:
            print("Swapped reference match too weak: %s" % report["reference_abs_swapped"])
            return 1

        normal_csv = run([
            "--csv", "--reference", paths["ref"], paths["normal"],
        ])
        rows = list(csv.DictReader(io.StringIO(normal_csv)))
        if len(rows) != 1 or rows[0]["verdict"] != "OK":
            print("Unexpected CSV report: %s" % normal_csv)
            return 1

        batch_json = run(["--json", paths["polarity"], paths["normal"]], expected_rc=2)
        batch_reports = [json.loads(line) for line in batch_json.strip().splitlines()]
        if len(batch_reports) != 2:
            print("Batch JSON should contain two reports")
            return 1
        if batch_reports[0]["verdict"] != "POLARITY_REVERSED" or \
                batch_reports[1]["verdict"] != "INCONCLUSIVE":
            print("Unexpected batch verdicts: %s" % batch_reports)
            return 1

        missing = run([os.path.join(temporary, "does-not-exist.wav")], expected_rc=1)
        if "ERROR" not in missing:
            print("Missing file should produce an audit error")
            return 1

        print("    channel audit CLI end-to-end tests : ok")
        return 0
    finally:
        shutil.rmtree(temporary, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
