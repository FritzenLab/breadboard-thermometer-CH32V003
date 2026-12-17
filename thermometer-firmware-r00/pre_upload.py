"""Recover CH32V003 SWIO before each PlatformIO upload.

Place alongside platformio.ini and configure:
    extra_scripts = post:pre_upload.py
"""

from pathlib import Path
import subprocess

Import("env")  # Provided by PlatformIO/SCons, not regular Python.


def erase_before_upload(source, target, env):
    wlink = Path.home() / ".platformio" / "packages" / "tool-wlink" / "wlink.exe"
    if not wlink.is_file():
        raise RuntimeError(f"wlink.exe not found: {wlink}")

    command = [str(wlink), "erase", "--method", "power-off", "--chip", "ch32v003"]
    print("\n[pre_upload] Performing CH32V003 power-off erase...")
    result = subprocess.run(command, check=False)
    if result.returncode != 0:
        raise RuntimeError(
            f"Power-off erase failed (exit code {result.returncode}); upload aborted."
        )
    print("[pre_upload] Erase command completed; starting upload.\n")


env.AddPreAction("upload", erase_before_upload)
