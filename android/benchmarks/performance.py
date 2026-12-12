"""Compatibility entry point for the Android performance benchmark CLI."""

from pathlib import Path
import runpy


if __name__ == "__main__":
    runpy.run_path(str(Path(__file__).with_name("performance") / "benchmark.py"), run_name="__main__")
