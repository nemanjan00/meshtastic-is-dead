#pragma once
// Build identity: the git commit hackmesh was built from. HACKMESH_GIT_HASH is
// injected at compile time by scripts/gitver.py (a PlatformIO pre-build script,
// wired via extra_scripts in platformio.ini). Falls back to "unknown" when git
// isn't available at build time.
#ifndef HACKMESH_GIT_HASH
#define HACKMESH_GIT_HASH "unknown"
#endif
