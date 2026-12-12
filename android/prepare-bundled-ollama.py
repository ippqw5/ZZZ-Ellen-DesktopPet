"""Prepare the ARM64 Ollama runtime that ships inside the Android APK."""

import argparse
import hashlib
import io
from pathlib import Path
import tarfile
import urllib.request


REPOSITORY = "https://packages.termux.dev/apt/termux-main/pool/main"
PACKAGES = {
    "ollama_0.40.21_aarch64.deb": ("o/ollama", "6380747460a5212c7d3f90c35f7e9a7dfa9597f36228ca85758355f531f457d9"),
    "libc++_30_aarch64.deb": ("libc/libc++", "53d0b84a7ba7459024257cb94d5b136fe13ef858567f65a8064b35950799f2ca"),
    "libandroid-spawn_0.3_aarch64.deb": ("liba/libandroid-spawn", "7988fa788ef48ab5da9660443905a2e4099ac36221739d72f5c39acc644b4d1c"),
}
TERMUX_PREFIX = "data/data/com.termux/files/usr"


def package_contents(directory, name):
    pool, digest = PACKAGES[name]
    path = directory / name
    if path.is_file():
        contents = path.read_bytes()
    else:
        url = f"{REPOSITORY}/{pool}/{name}"
        print(f"Downloading {name}", flush=True)
        with urllib.request.urlopen(url, timeout=60) as response:
            contents = response.read()
    if hashlib.sha256(contents).hexdigest() != digest:
        raise ValueError(f"Checksum mismatch for {path}. Use the specified Termux package build.")
    if not path.is_file():
        path.write_bytes(contents)
    return contents


def data_archive(contents):
    with io.BytesIO(contents) as deb:
        if deb.read(8) != b"!<arch>\n":
            raise ValueError("Invalid Debian package archive")
        while header := deb.read(60):
            name = header[:16].decode("ascii").strip().rstrip("/")
            size = int(header[48:58])
            if name.startswith("data.tar"):
                return tarfile.open(fileobj=io.BytesIO(deb.read(size)), mode="r:*")
            deb.seek(size + size % 2, io.SEEK_CUR)
    raise ValueError("Debian package does not contain data.tar")


def read_file(archive, path):
    with archive.extractfile(f"./{TERMUX_PREFIX}/{path}") as stream:
        return stream.read()


def main():
    android = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packages-dir", type=Path, default=android.parent / "out/android-ollama-packages",
                        help="Local cache or folder with archived Termux .deb files")
    opts = parser.parse_args()
    opts.packages_dir.mkdir(parents=True, exist_ok=True)
    versions = {name: package_contents(opts.packages_dir, name) for name in PACKAGES}

    binaries = {}
    licenses = {"libcxx-LICENSE.txt": (android / "third-party/ollama/libcxx-LICENSE.txt").read_bytes()}
    with data_archive(versions["ollama_0.40.21_aarch64.deb"]) as archive:
        binaries["libollama_bin.so"] = read_file(archive, "bin/ollama")
        binaries["libollama_llama_server.so"] = read_file(archive, "lib/ollama/llama-server")
        for member in archive.getmembers():
            parent, _, name = member.name.rpartition("/")
            if parent == f"./{TERMUX_PREFIX}/lib/ollama" and member.isfile():
                if name.startswith(("libggml", "libllama", "libmtmd")) and name.endswith(".so"):
                    binaries[name] = read_file(archive, f"lib/ollama/{name}")
                elif name.endswith("_LICENSE"):
                    licenses[f"{name}.txt"] = read_file(archive, f"lib/ollama/{name}")
        licenses["ollama-LICENSE.txt"] = read_file(archive, "share/doc/ollama/copyright")
    with data_archive(versions["libandroid-spawn_0.3_aarch64.deb"]) as archive:
        binaries["libandroid-spawn.so"] = read_file(archive, "lib/libandroid-spawn.so")
        licenses["libandroid-spawn-LICENSE.txt"] = read_file(archive, "share/doc/libandroid-spawn/LICENSE")
    with data_archive(versions["libc++_30_aarch64.deb"]) as archive:
        binaries["libc++_shared.so"] = read_file(archive, "lib/libc++_shared.so")

    generated = android / "build/generated/ollama"
    for relative_dir, files, pattern in (
        ("jniLibs/arm64-v8a", binaries, "*.so"),
        ("assets/ollama-licenses", licenses, "*.txt"),
    ):
        target = generated / relative_dir
        target.mkdir(parents=True, exist_ok=True)
        for name, contents in files.items():
            (target / name).write_bytes(contents)
        for old in target.glob(pattern):
            if old.is_file() and old.name not in files:
                old.unlink()
    print(f"Prepared Ollama runtime with {len(binaries)} native files and {len(licenses)} notices.")


if __name__ == "__main__":
    main()
