#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build downloadable bundled-core packages using the target's native ABI."""
from __future__ import annotations

import argparse
import io
import os
from pathlib import Path
import re
import shutil
import shlex
import stat
import subprocess
import sys
import tarfile

from ci_metadata import version
from fetch_core_sdk import native_arch
from check_elf import inspect


ROOT = Path(__file__).resolve().parents[1]
TARGETS = {
    "debian13": "DEB", "ubuntu2404": "DEB", "fedora43": "RPM",
    "opensuse-tumbleweed": "RPM", "arch": None,
}


def run(args: list[str | Path], **kwargs) -> subprocess.CompletedProcess:
    kwargs.setdefault("text", True)
    try:
        return subprocess.run([str(value) for value in args], check=True, **kwargs)
    except subprocess.CalledProcessError as error:
        if error.stderr:
            print(error.stderr.decode(errors="replace") if isinstance(error.stderr, bytes)
                  else error.stderr, file=sys.stderr)
        raise


def arch_package_config(directory: Path, system_config: Path = Path('/etc/makepkg.conf')) -> tuple[Path, Path]:
    packages = directory / 'packages'
    if packages.exists():
        shutil.rmtree(packages)
    packages.mkdir()
    config = directory / 'makepkg.conf'
    config.write_text(f"source {shlex.quote(str(system_config))}\n"
                      "PKGEXT='.pkg.tar.zst'\n"
                      f"PKGDEST={shlex.quote(str(packages))}\n"
                      "COMPRESSZST=(zstd -c -T2 -3 -)\n")
    return config, packages


def copy_arch_package(packages: Path, destination: Path) -> None:
    found = list(packages.glob('*.pkg.tar.zst'))
    if len(found) != 1:
        raise ValueError(f'Expected one zstd Arch package in {packages}; found: '
                         f'{sorted(path.name for path in packages.iterdir())}')
    shutil.copy2(found[0], destination)


def version_tuple(value: str) -> tuple[int, ...]:
    return tuple(int(part) for part in value.split("."))


def verify_package_permissions(package: Path) -> None:
    if package.suffix == ".rpm":
        listing = run(["rpm", "-qp", "--queryformat",
                       "[%{FILENAMES}\\t%{FILEMODES:octal}\\n]", package], capture_output=True).stdout
        directories = []
        for line in listing.splitlines():
            name, mode = line.split("\t")
            if stat.S_ISDIR(int(mode, 8)):
                directories.append((name, stat.S_IMODE(int(mode, 8))))
    else:
        if package.name.endswith(".tar.gz"):
            payload = package.read_bytes()
        elif package.suffix == ".deb":
            payload = run(["dpkg-deb", "--fsys-tarfile", package], capture_output=True, text=False).stdout
        else:
            # Read the original tar metadata without a lossy archive-format
            # conversion of makepkg's extended attributes.
            payload = run(["zstd", "--decompress", "--stdout", package],
                          capture_output=True, text=False).stdout
        with tarfile.open(fileobj=io.BytesIO(payload), mode="r:*") as archive:
            directories = [(entry.name, entry.mode) for entry in archive if entry.isdir()]
    if not directories:
        raise ValueError(f"No directory metadata found in {package.name}")
    for name, mode in directories:
        if mode != 0o755:
            raise ValueError(f"Directory permissions must be 0755 in {package.name}: {name} ({mode:04o})")
    print(f"Validated directory permissions in {package.name}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--target", choices=TARGETS, required=True)
    parser.add_argument("--arch", choices=("x86_64", "aarch64"), default=native_arch())
    parser.add_argument("--core-prefix", type=Path, required=True)
    parser.add_argument("--max-glibc", required=True, help="Target release limit, or native for rolling targets")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--model-dir", type=Path, help="Explicit fixed-model path for release inference")
    parser.add_argument("--require-model", action="store_true")
    args = parser.parse_args()
    if args.require_model and args.model_dir is None:
        raise ValueError("Release inference requires --model-dir")
    if args.model_dir is not None:
        from fetch_model import FILES
        args.model_dir = args.model_dir.resolve(strict=True)
        for name in FILES:
            if not (args.model_dir / name).is_file() or (args.model_dir / name).stat().st_size == 0:
                raise ValueError(f"Release model is missing {name}")
    if args.arch != native_arch():
        raise ValueError("Build and test packages on the matching native architecture")
    prefix = args.core_prefix.resolve()
    core = prefix / "lib/libphono_core.so"
    header = prefix / "include/phono-core/phono_api.h"
    licenses = prefix / "share/licenses/phono-core"
    for required in (core, header, licenses / "LICENSE"):
        if not required.is_file():
            raise ValueError(f"Core artifact contract is missing {required}")
    project_version = version()
    package_name = f"phono-fcitx5-addon-{args.arch}-{project_version}-{args.target}"
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    build = ROOT / "build" / f"ci-{args.target}-{args.arch}"
    package_root = build / "package-root"
    if package_root.exists():
        shutil.rmtree(package_root)
    host_glibc = run(["getconf", "GNU_LIBC_VERSION"], capture_output=True).stdout.strip().split()[-1]
    max_glibc = host_glibc if args.max_glibc == "native" else args.max_glibc
    cpp_runtime = run(["g++", "-print-file-name=libstdc++.so.6"], capture_output=True).stdout.strip()
    runtime_versions = run(["readelf", "--version-info", cpp_runtime], capture_output=True).stdout
    cpp_limits = {}
    for namespace in ("GLIBCXX", "CXXABI"):
        found = re.findall(rf"\b{namespace}_([0-9]+(?:\.[0-9]+)+)\b", runtime_versions)
        if not found:
            raise ValueError(f"No {namespace} definitions in the native C++ runtime")
        cpp_limits[namespace] = max(found, key=version_tuple)
    inspect(core, max_glibc="2.28", max_glibcxx="3.4.32", max_cxxabi="1.3.14",
            no_rpath=True, c_api_only=True)
    inspect(core, max_glibc=max_glibc, max_glibcxx=cpp_limits["GLIBCXX"],
            max_cxxabi=cpp_limits["CXXABI"])
    run(["cmake", "-S", ROOT, "-B", build, "-G", "Ninja",
         "-DCMAKE_TOOLCHAIN_FILE=", "-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_INSTALL_PREFIX=/usr", "-DPHONO_BUNDLE_CORE=ON",
         f"-DPHONO_SDK_PREFIX={prefix}",
         f"-DPHONO_CORE_LICENSE_ROOT={licenses}",
         f"-DPHONO_CORE_DEPENDENCY_LICENSE_ROOT={licenses.parent}", "-DBUILD_TESTING=ON"])
    run(["cmake", "--build", build, "--parallel", str(args.jobs)])
    test_env = os.environ.copy()
    test_env.pop("PHONO_TEST_MODEL_DIR", None)
    run(["ctest", "--test-dir", build, "--output-on-failure"], env=test_env)
    if args.model_dir is not None:
        test_env["PHONO_TEST_MODEL_DIR"] = str(args.model_dir / "model")
        test_env["PHONO_TEST_DICTIONARY_DIR"] = str(args.model_dir / "base")
        run(["ctest", "--test-dir", build, "--output-on-failure", "-R", "^(load|memory|lexicon_storage)_tests$"], env=test_env)
    environment = os.environ.copy()
    environment["DESTDIR"] = str(package_root)
    run(["cmake", "--install", build], env=environment)
    run([sys.executable, ROOT / "tools/verify_install.py", package_root,
         "--bundled-core", "--require-shuangpin"])
    addon = next(package_root.glob("usr/**/fcitx5/libphono.so"))
    run([sys.executable, ROOT / "tools/check_elf.py", addon,
         "--max-glibc", max_glibc, "--max-glibcxx", cpp_limits["GLIBCXX"],
         "--max-cxxabi", cpp_limits["CXXABI"]])
    # Exercise the installed DSO, including its private-core RUNPATH. The user
    # does not need a separately installed core package or LD_LIBRARY_PATH.
    addon_dir = addon.parent
    loader_env = os.environ.copy()
    loader_env.pop("PHONO_TEST_MODEL_DIR", None)
    loader_env.pop("LD_LIBRARY_PATH", None)
    loader_env["XDG_CONFIG_HOME"] = str(build / "installed-loader/config")
    loader_env["XDG_DATA_HOME"] = str(build / "installed-loader/data")
    loader_env["FCITX_DATA_DIRS"] = f"{package_root}/usr/share/fcitx5:/usr/share/fcitx5"
    loader_env["FCITX_ADDON_DIRS"] = f"{addon_dir}:/usr/lib/fcitx5:/usr/lib64/fcitx5"
    run([build / "load_tests"], env=loader_env)
    generators = ["TGZ"]
    if TARGETS[args.target]:
        generators.append(TARGETS[args.target])
    for generator in generators:
        run(["cpack", "--config", build / "CPackConfig.cmake", "-G", generator,
             "-B", build / "packages"])
    if args.target == "arch":
        arch_dir = build / "arch-package"
        arch_dir.mkdir(exist_ok=True)
        shutil.copy2(build / "ci/PKGBUILD", arch_dir / "PKGBUILD")
        arch_config, arch_packages = arch_package_config(arch_dir)
        arch_env = os.environ.copy()
        arch_env["PHONO_PACKAGE_ROOT"] = str(package_root)
        if os.geteuid() == 0:
            # makepkg requires a non-root builder; source/core remain read-only.
            if subprocess.run(["id", "phono-builder"], capture_output=True).returncode:
                run(["useradd", "--create-home", "phono-builder"])
            run(["chown", "-R", "phono-builder:phono-builder", arch_dir])
            run(["runuser", "-u", "phono-builder", "--", "makepkg", "--config", arch_config, "--cleanbuild", "--force", "--nosign"],
                cwd=arch_dir, env=arch_env)
        else:
            run(["makepkg", "--config", arch_config, "--cleanbuild", "--force", "--nosign"], cwd=arch_dir, env=arch_env)
        copy_arch_package(arch_packages, output / f"{package_name}.pkg.tar.zst")
    for pattern in ("*.tar.gz", "*.deb", "*.rpm"):
        for package in (build / "packages").glob(pattern):
            suffix = ".tar.gz" if package.name.endswith(".tar.gz") else package.suffix
            shutil.copy2(package, output / f"{package_name}{suffix}")
    # Inspect the actual CPack archive after generation, not only DESTDIR.
    archive = output / f"{package_name}.tar.gz"
    archive_root = build / "archive-root"
    if archive_root.exists():
        shutil.rmtree(archive_root)
    archive_root.mkdir()
    verify_package_permissions(archive)
    # Python's data filter deliberately discards directory modes. Check archive
    # metadata above, then create extracted directories with the standard mode
    # even on builders whose ambient umask is 000.
    previous_umask = os.umask(0o022)
    try:
        with tarfile.open(archive) as tar:
            tar.extractall(archive_root, filter="data")
    finally:
        os.umask(previous_umask)
    run([sys.executable, ROOT / "tools/verify_install.py", archive_root,
         "--bundled-core", "--require-shuangpin"])
    # Also install the real native package, so malformed package dependencies
    # or an incorrect native file manifest cannot hide behind a passing TGZ.
    extension = {"DEB": ".deb", "RPM": ".rpm", None: ".pkg.tar.zst"}[TARGETS[args.target]]
    native = output / f"{package_name}{extension}"
    verify_package_permissions(native)
    if args.target in ("debian13", "ubuntu2404"):
        run(["apt-get", "install", "--reinstall", "-y", native])
    elif args.target == "fedora43":
        action = "reinstall" if subprocess.run(["rpm", "-q", "fcitx5-phono"], capture_output=True).returncode == 0 else "install"
        run(["dnf", action, "-y", "--nogpgcheck", "--setopt=install_weak_deps=False", native])
    elif args.target == "opensuse-tumbleweed":
        run(["zypper", "--non-interactive", "install", "--force", "--no-recommends", "--allow-unsigned-rpm", native])
    else:
        run(["pacman", "-U", "--noconfirm", native])
    installed_env = loader_env.copy()
    installed_env["XDG_CONFIG_HOME"] = str(build / "native-loader/config")
    installed_env["XDG_DATA_HOME"] = str(build / "native-loader/data")
    installed_env["FCITX_DATA_DIRS"] = "/usr/share/fcitx5"
    installed_env["FCITX_ADDON_DIRS"] = f"/{addon_dir.relative_to(package_root)}"
    run([build / "load_tests"], env=installed_env)
    if args.model_dir is not None:
        installed_env["PHONO_TEST_MODEL_DIR"] = str(args.model_dir / "model")
        installed_env["PHONO_TEST_DICTIONARY_DIR"] = str(args.model_dir / "base")
        run([build / "load_tests"], env=installed_env)
    print(f"Downloadable binary packages: {output}")


if __name__ == "__main__":
    main()
