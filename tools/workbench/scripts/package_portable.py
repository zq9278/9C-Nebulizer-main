"""Assemble the Windows distribution with validated, previously built firmware."""
import hashlib
from pathlib import Path
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[1]
RELEASE = ROOT / "release"


def main():
    release = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else RELEASE
    app = release / "win-unpacked"
    if not (app / "NebulizerStudio.exe").is_file():
        raise SystemExit("Build the Windows directory before packaging.")
    for name in ("9C-Nebulizer-mist.hex", "nebulizer_factory.hex", "nebulizer.nfu", "nebulizer.elf"):
        if not (app / "firmware" / name).is_file():
            raise SystemExit(f"Missing packaged firmware: {name}. Run npm run dist.")
    files = {p.relative_to(app).as_posix(): p for p in app.rglob("*") if p.is_file()}
    files["README.md"] = ROOT / "README.md"
    for file in files.values():
        if not file.is_file():
            raise SystemExit(f"Missing distribution file: {file}")
    output = release / "NebulizerStudio-win-x64.zip"
    temporary = output.with_suffix(".tmp")
    with zipfile.ZipFile(temporary, "w", zipfile.ZIP_DEFLATED) as archive:
        checksums = []
        for name, file in sorted(files.items()):
            with file.open("rb") as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
            checksums.append(f"{digest}  {name}")
            archive.write(file, name)
        archive.writestr("SHA256SUMS.txt", "\n".join(checksums) + "\n")
    temporary.replace(output)
    print(output)


if __name__ == "__main__":
    main()
