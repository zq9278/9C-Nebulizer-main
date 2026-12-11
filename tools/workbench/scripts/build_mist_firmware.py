"""Build the sibling 9C mist firmware used in the Windows release."""
from pathlib import Path
import subprocess
import sys

WORKBENCH = Path(__file__).resolve().parents[1]
PROJECT = WORKBENCH.parents[2] / "9C-Nebulizer-mist"
IMAGE = PROJECT / "build" / "Release" / "9C-Nebulizer-mist"


def main():
    if not (PROJECT / "CMakeLists.txt").is_file():
        raise SystemExit(f"Missing mist firmware project: {PROJECT}")
    subprocess.run(["cmake", "--preset", "Release"], cwd=PROJECT, check=True)
    subprocess.run(["cmake", "--build", "--preset", "Release"], cwd=PROJECT, check=True)
    output = IMAGE.with_suffix(".hex")
    sys.path.insert(0, str(WORKBENCH.parent))
    from device_io.factory import MistImage

    temporary_hex = IMAGE.with_name(IMAGE.name + ".pending.hex")
    try:
        subprocess.run(
            ["arm-none-eabi-objcopy", "-O", "ihex", str(IMAGE.with_suffix(".elf")), str(temporary_hex)],
            check=True,
        )
        image = MistImage(temporary_hex)
        temporary_hex.replace(output)
    finally:
        temporary_hex.unlink(missing_ok=True)
    print(f"{output}: {image.app_length} bytes; full Flash SHA256 {image.sha256}")


if __name__ == "__main__":
    main()
