"""Summarize battery-side power from power.sh while the phone was discharging."""

import argparse
import csv
from statistics import mean, median


def summarize(rows):
    samples = {"home": [], "30": [], "0": []}
    for row in rows:
        samples[row["phase"]].append((
            float(row["uptime_s"]), int(row["current_uA"]), int(row["voltage_mV"])
        ))
    watts = {}
    for phase, values in samples.items():
        if len(values) < 2 or values[-1][0] - values[0][0] < 37:
            raise ValueError(f"Incomplete 40 s sample for {phase}")
        if len({ua for _, ua, _ in values}) == 1:
            raise ValueError(f"Current never changed for {phase}. Check battery refresh support")
        if any(mv <= 0 for _, _, mv in values):
            raise ValueError(f"Invalid voltage for {phase}")
        # Vendor current polarity varies. All samples were taken on battery.
        readings = [ua * mv / 1e9 for _, ua, mv in values]
        watts[phase] = abs(mean(readings)), abs(median(readings))
        if not watts[phase][0]:
            raise ValueError(f"No current reading for {phase}")
    return watts


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv_file")
    args = parser.parse_args()
    with open(args.csv_file, newline="", encoding="utf-8") as data:
        power = summarize(csv.DictReader(data))
    for phase, label in [("home", "桌面空载"), ("30", "30 FPS"), ("0", "不限帧")]:
        avg, typical = power[phase]
        print(f"{label}  平均 {avg:.2f} W  中位数 {typical:.2f} W  相对桌面均值 {avg-power['home'][0]:+.2f} W")
