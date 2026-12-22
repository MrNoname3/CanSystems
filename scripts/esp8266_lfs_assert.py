"""Builds the core's LittleFS with scripts/lfs_assert.h, which keeps its checks and drops their text.

lfs.c takes LFS_ASSERT from the command line or a header it includes first; the function-like
macro cannot pass through the shell unquoted, so the header is forced in for lfs.c alone.
"""

from pathlib import Path

Import("env")

HEADER = str(Path(env.subst("$PROJECT_DIR")) / "scripts" / "lfs_assert.h")


def with_lfs_assert(env, node):
    return env.Object(node, CCFLAGS=env["CCFLAGS"] + ["-include", HEADER])


env.AddBuildMiddleware(with_lfs_assert, "*/LittleFS/src/lfs.c")
