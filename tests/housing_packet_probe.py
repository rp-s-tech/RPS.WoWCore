"""Build isolated C++20 packet probes against the core's housing headers."""

import shutil
import subprocess
from pathlib import Path


CORE = Path(__file__).resolve().parents[1]
SRC = CORE / "src"
GAME = SRC / "server/game"
RP = GAME / "RolePlay"
COMPILER = shutil.which("cl.exe") or shutil.which("g++") or shutil.which("clang++")


def build_probe(root, *extra_sources, gnu_flags=()):
    includes = (root, RP, GAME / "Housing", GAME / "Entities/Object", SRC / "common",
                SRC / "common/Utilities", SRC / "server/database/Database", CORE / "dep/fmt/include")
    if Path(COMPILER).name.lower() == "cl.exe":
        flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", *(f"/I{p}" for p in includes), "/Fe:probe.exe"]
    else:
        flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", *gnu_flags,
                 *(f"-I{p}" for p in includes), "-o", "probe"]
    subprocess.run([COMPILER, *flags, "probe.cpp", *extra_sources], cwd=root, check=True)
