# PlatformIO pre-build: stamp the build with the git commit hackmesh was built
# from, as -D HACKMESH_GIT_HASH="<short>[-dirty]". screen.cpp shows it on the
# Device info page; the web build (web/build.js) computes the same string for the
# dashboard topbar. include/version.h supplies a fallback when git is missing.
Import("env")  # noqa: F821  (injected by PlatformIO's SConscript runner)
import subprocess


def _git(args, default=""):
    try:
        return (
            subprocess.check_output(["git"] + args, stderr=subprocess.DEVNULL)
            .decode("utf-8")
            .strip()
        )
    except Exception:
        return default


sha = _git(["rev-parse", "--short=7", "HEAD"], "unknown")

# Flag the build dirty only when THIS project's subtree ('.') has uncommitted
# changes — the parent meshtastic-is-dead repo carries submodule pointer churn
# (protobufs, firmware…) that would otherwise mark every hackmesh build dirty.
dirty = ""
if sha != "unknown":
    if subprocess.call(
        ["git", "diff", "--quiet", "HEAD", "--", "."],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    ) != 0:
        dirty = "-dirty"

ver = sha + dirty
print(f"hackmesh git version: {ver}")
env.Append(CPPDEFINES=[("HACKMESH_GIT_HASH", env.StringifyMacro(ver))])  # noqa: F821
