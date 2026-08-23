#!/bin/bash
# fuzz-local.sh — build & run the Meshtastic router fuzzer locally (no container,
# NO changes to the firmware submodule: everything happens in a git worktree).
#
# Usage:
#   scripts/fuzz-local.sh [git-ref]     # default: current submodule HEAD
#
# What it does (idempotent — reruns are incremental):
#   1. builds the fuzz deps (yaml-cpp/orcania/yder/ulfius/libmicrohttpd/libgpiod,
#      libi2c, smbus.h) into /tmp/fuzzprefix
#   2. checks out <git-ref> into the worktree /tmp/fw-fuzz-<ref>
#   3. writes our own PlatformIO glue scripts to /tmp (the OSS-Fuzz container
#      scripts assume libc++, llvm-ar, static glibc and /usr/lib paths)
#   4. generates the attack corpus (scripts/gen_attack_corpus.mjs)
#   5. builds -> /tmp/fw-pio-<ref>/build/native/meshtasticd and runs the corpus
#
# Each input that aborts the target = the attack still lands on that version.
set -e
HACKMESH="$(cd "$(dirname "$0")/.." && pwd)"
FW="$HACKMESH/../firmware"
REF="${1:-$(git -C "$FW" rev-parse --short HEAD)}"
WT="/tmp/fw-fuzz-$REF"
WORK="/tmp/fw-pio-$REF"
P=/tmp/fuzzprefix

echo "=== ref $REF -> $WT"

# --- 1) deps -----------------------------------------------------------------
if [ ! -f "$P/lib/libulfius.a" ]; then
  echo "=== building dep libs into $P (one time)"
  mkdir -p /tmp/fuzzsrc "$P"
  cd /tmp/fuzzsrc
  [ -d yaml-cpp ] || git clone -q --depth 1 https://github.com/jbeder/yaml-cpp.git
  [ -d orcania ] || git clone -q --depth 1 https://github.com/babelouest/orcania.git
  [ -d yder ] || git clone -q --depth 1 https://github.com/babelouest/yder.git
  [ -d ulfius ] || git clone -q --depth 1 https://github.com/babelouest/ulfius.git
  [ -d libmicrohttpd ] || git clone -q --depth 1 https://github.com/Karlson2k/libmicrohttpd.git
  [ -d libgpiod ] || git clone -q --depth 1 https://github.com/brgl/libgpiod.git
  [ -d i2c-tools ] || git clone -q --depth 1 https://github.com/mozilla-b2g/i2c-tools.git
  export PKG_CONFIG_PATH=$P/lib/pkgconfig CMAKE_PREFIX_PATH=$P
  cmake -S yaml-cpp -B yc -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_PREFIX=$P -DYAML_CPP_BUILD_TESTS=OFF -DYAML_CPP_BUILD_TOOLS=OFF >/dev/null && cmake --build yc -j"$(nproc)" >/dev/null && cmake --install yc >/dev/null
  cmake -S orcania -B or -DBUILD_STATIC=ON -DBUILD_SHARED=OFF -DCMAKE_INSTALL_PREFIX=$P -DBUILD_BASE64URL=OFF >/dev/null && cmake --build or -j"$(nproc)" >/dev/null && cmake --install or >/dev/null
  cmake -S yder -B yd -DBUILD_STATIC=ON -DBUILD_SHARED=OFF -DWITH_JOURNALD=OFF -DCMAKE_INSTALL_PREFIX=$P >/dev/null && cmake --build yd -j"$(nproc)" >/dev/null && cmake --install yd >/dev/null
  (cd libmicrohttpd && autoreconf -fi >/dev/null 2>&1; ./configure --prefix=$P --disable-shared --enable-static --disable-https --disable-doc --disable-examples CFLAGS="-fPIC -O2" >/dev/null && make -j"$(nproc)" >/dev/null && make install >/dev/null)
  (cd libgpiod && meson setup build --prefix=$P --default-library=static -Dtools=disabled -Dtests=disabled >/dev/null 2>&1 && ninja -C build >/dev/null 2>&1 && ninja -C build install >/dev/null 2>&1)
  cmake -S ulfius -B ul -DBUILD_STATIC=ON -DBUILD_SHARED=OFF -DWITH_JANSSON=OFF -DWITH_CURL=OFF -DWITH_WEBSOCKET=OFF -DCMAKE_INSTALL_PREFIX=$P >/dev/null && cmake --build ul -j"$(nproc)" >/dev/null && cmake --install ul >/dev/null
  gcc -fPIC -O2 -Ii2c-tools/include -c i2c-tools/lib/smbus.c -o /tmp/smbus.o
  ar rcs $P/lib/libi2c.a /tmp/smbus.o && ranlib $P/lib/libi2c.a
  mkdir -p $P/include/i2c && cp i2c-tools/include/i2c/smbus.h $P/include/i2c/
fi
# portduino package bug (fixed in the package CACHE, not any repo):
# WiFiServer.cpp wraps the C++ logging.h in extern "C" -> arduino::log gets C
# linkage -> collides with math.h's ::log under clang. Lift it out, idempotent.
python3 - <<'PYPATCH'
import re, glob, os
for f in glob.glob(os.path.expanduser("~/.platformio/packages/framework-portduino/libraries/WiFi/src/*.cpp")):
    s = open(f).read()
    m = re.search(r'extern "C" \{\n(.*?)\n\}\n', s, re.S)
    if not m or '#include "logging.h"' not in m.group(1):
        continue
    block = m.group(1).replace('#include "logging.h"\n', '')
    s = s[:m.start()] + 'extern "C" {\n' + block + '\n}\n#include "logging.h"\n' + s[m.end():]
    open(f, 'w').write(s)
    print("patched", f)
PYPATCH

# --- 2) worktree -------------------------------------------------------------
git -C "$FW" worktree prune 2>/dev/null  # clear registrations of deleted dirs
[ -d "$WT" ] || git -C "$FW" worktree add --detach "$WT" "$REF"
cp "$FW/.clusterfuzzlite/router_fuzzer.cpp" "$WT/src/fuzzer.cpp"
cd "$WT"
# fuzzer source predates the NodeDB restructure (94bb21ecc) — drop the stale lines
python3 - <<'PY'
p = 'src/fuzzer.cpp'
s = open(p).read()
old = '''    meshtastic_NodeInfoLite *info = nodeDB->getMeshNode(nodeDB->getNodeNum());
    info->has_position = true;
    info->position = TypeConversions::ConvertToPositionLite(fixedGPS);
'''
s = s.replace(old, '')
# portduino_config (log level + maxtophone) doesn't exist on older portduino
# trees; both are optional niceties — drop them so the fuzzer builds everywhere.
for line in ['    portduino_config.logoutputlevel = level_error;\n',
             '    portduino_config.maxtophone = 5;\n']:
    s = s.replace(line, '')
open(p, 'w').write(s)  # single write — a second write would undo the removals
PY

# --- 2a) deadlock hunting (worktree-only) -------------------------------------
# Upstream stubs concurrency::Lock out ENTIRELY on portduino (#else no-ops), so
# the whole deadlock class is invisible to the native harness. Overwrite
# Lock.h/Lock.cpp with a pthread ERRORCHECK mutex: a same-thread re-lock
# returns EDEADLK -> abort (self-deadlock = harness crash). A cross-thread
# wedge now blocks for real and is caught by the per-input alarm below.
cat > src/concurrency/Lock.h <<'LOCKH'
#pragma once
// fuzz-local: instrumented Lock (worktree-only overwrite, native builds).
#include "../freertosinc.h"
#ifdef HAS_FREE_RTOS
#error "fuzz-local instrumented Lock is for native (no FreeRTOS) builds only"
#endif
#include <pthread.h>
namespace concurrency
{
class Lock
{
  public:
    Lock();
    ~Lock();
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;
    void lock();
    void unlock();

  private:
    pthread_mutex_t handle;
};
} // namespace concurrency
LOCKH
cat > src/concurrency/Lock.cpp <<'LOCKCPP'
// fuzz-local: instrumented Lock (worktree-only overwrite, native builds).
#include "Lock.h"
#include <cstdio>
#include <cstdlib>
namespace concurrency
{
Lock::Lock()
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&handle, &a);
    pthread_mutexattr_destroy(&a);
}
Lock::~Lock() { pthread_mutex_destroy(&handle); }
void Lock::lock()
{
    int rc = pthread_mutex_lock(&handle);
    if (rc != 0) { // EDEADLK: same thread already holds it
        fprintf(stderr, "FATAL: concurrency::Lock self-deadlock (rc=%d)\n", rc);
        abort();
    }
}
void Lock::unlock()
{
    int rc = pthread_mutex_unlock(&handle);
    if (rc != 0) {
        fprintf(stderr, "FATAL: concurrency::Lock bad unlock (rc=%d)\n", rc);
        abort();
    }
}
} // namespace concurrency
LOCKCPP
# Per-input watchdog: a hang (cross-thread deadlock, infinite loop) kills the
# process via SIGALRM = a libFuzzer "deadly signal" crash. Cheap alarm() beats
# a monitor thread, and libFuzzer reports it per-input.
python3 - <<'PY'
p = 'src/fuzzer.cpp'
s = open(p).read()
if '#include <unistd.h>' not in s:
    s = s.replace('#include <thread>\n', '#include <thread>\n#include <unistd.h>\n', 1)
old = '''    router->enqueueReceivedMessage(packetPool.allocCopy(p));
    runLoopOnce();'''
new = '''    alarm(20); // fuzz-local: hang detector (deadlock/loop -> deadly signal)
    router->enqueueReceivedMessage(packetPool.allocCopy(p));
    runLoopOnce();
    alarm(0);'''
if old in s and new not in s:
    s = s.replace(old, new, 1)
open(p, 'w').write(s)
PY

# --- 2b) wire our glue into the worktree's platformio.ini. HEAD reads the
# PLATFORMIO_EXTRA_SCRIPTS env var; older trees (2.7.x) don't, so add the
# scripts to the ini directly (worktree-local; the submodule stays pristine).
if ! grep -q "fuzz-pre.py" platformio.ini; then
python3 - <<'PYINI'
p = 'platformio.ini'
s = open(p).read()
if 'extra_scripts = bin/platformio-custom.py' in s:  # 2.7.x single-line form
    s = s.replace('extra_scripts = bin/platformio-custom.py',
                  'extra_scripts =\n    pre:/tmp/fuzz-pre.py\n    bin/platformio-custom.py\n    post:/tmp/fuzz-post.py')
    # The 2.7.x platform fork discards extra-script env edits, so flags must go
    # DIRECTLY into the native env's build_flags (worktree-local file).
    import os
    v = 'variants/native/portduino/platformio.ini'
    if not os.path.exists(v):  # older trees (2.6.x) keep portduino at the root
        v = 'variants/portduino/platformio.ini'
    t = open(v).read()
    extra = ('build_flags = ${native_base.build_flags}\n'
             '  -I /tmp/fuzzprefix/include -D HAS_SCREEN=0 -D MESHTASTIC_EXCLUDE_SCREEN=1\n'
             '  -Wno-narrowing -Wno-c++11-narrowing -fsanitize=fuzzer,address -include math.h\n'
             '  -L /tmp/fuzzprefix/lib\n'
             '  -L /tmp/fuzzprefix/lib\n'
             '  -lulfius -lyder -lorcania -lmicrohttpd -lgpiod -li2c -lyaml-cpp\n')
    t = t.replace('build_flags = ${native_base.build_flags}', extra, 1)
    open(v, 'w').write(t)
else:  # HEAD multi-line form: prepend pre:, replace the nrf post line's position
    s = s.replace('extra_scripts =\n	pre:bin/platformio-pre.py',
                  'extra_scripts =\n	pre:/tmp/fuzz-pre.py\n	pre:bin/platformio-pre.py')
    s = s.replace('	post:extra_scripts/nrf54l15_linker.py',
                  '	post:/tmp/fuzz-post.py\n	post:extra_scripts/nrf54l15_linker.py')
open(p, 'w').write(s)
PYINI
fi

# --- 3) glue scripts (our own; the container scripts assume its toolchain) ---
cat > /tmp/fuzz-pre.py <<PYEOF
"""fuzz-local: pre-build env setup (replaces the OSS-Fuzz container script)."""
import glob
import os
import shlex

from SCons.Script import DefaultEnvironment, Literal

env = DefaultEnvironment()
cxxflags = shlex.split(os.getenv("CXXFLAGS", ""))
sanitizer_flags = shlex.split(os.getenv("SANITIZER_FLAGS", ""))
lib_fuzzing_engine = shlex.split(os.getenv("LIB_FUZZING_ENGINE", ""))
statics = glob.glob("$P/lib/lib*.a") + glob.glob("$P/lib64/lib*.a")


def replaceStatic(lib):
    """Replace -l<libname> with the static .a from our prefix when we have it."""
    if not lib.startswith("-l"):
        return lib
    matches = [m for m in statics if m.endswith("/lib%s.a" % lib[2:])]
    return matches[0] if matches else lib


env.Append(
    CFLAGS=os.getenv("CFLAGS", ""),
    CXXFLAGS=cxxflags,
    LINKFLAGS=cxxflags + sanitizer_flags + lib_fuzzing_engine + ["-std=c++17"],
)
# Project libs interlink in the wrong order for static linking; re-scan all
# archives in a group at the end (glob is empty on a clean build -> run twice).
env.Append(_LIBFLAGS=[replaceStatic(s) for s in shlex.split(os.getenv("STATIC_LIBS", ""))]
           + [Literal("-Wl,--start-group")]
           + sorted(glob.glob("$WORK/build/native/lib*/lib*.a"))
           + ["$WORK/build/native/libFrameworkArduino.a", Literal("-Wl,--end-group"),
              Literal("-Wl,-rpath,$P/lib"), "-Wl,-z,origin"])
PYEOF
sed -i "s|\\$P|$P|g; s|\\$WORK|$WORK|g" /tmp/fuzz-pre.py

cp "$FW/.clusterfuzzlite/platformio-clusterfuzzlite-post.py" /tmp/fuzz-post.py
python3 - <<'PY'
p = '/tmp/fuzz-post.py'
s = open(p).read()
s = s.replace('''env = DefaultEnvironment()
''', '''env = DefaultEnvironment()
# The native platform builder force-selects gcc AFTER pre: scripts; swap to
# clang here (post: runs after the platform builder).
env.Replace(CC=os.getenv("TARGET_CC"), CXX=os.getenv("TARGET_CXX"),
            LINK=os.getenv("TARGET_LD"), AR=os.getenv("TARGET_AR"),
            RANLIB=os.getenv("TARGET_RANLIB"), OBJCOPY=os.getenv("TARGET_OBJCOPY"))
''')
open(p, 'w').write(s)
PY

# --- 4) corpus ---------------------------------------------------------------
node "$HACKMESH/scripts/gen_attack_corpus.mjs" /tmp/corpus

# --- 5) build (two passes: pass 2 links with the full archive group) ---------
mkdir -p /tmp/fuzzbin
printf '#!/bin/sh\nexec clang "$@"\n' > /tmp/fuzzbin/gcc
printf '#!/bin/sh\nexec clang++ "$@"\n' > /tmp/fuzzbin/g++
chmod +x /tmp/fuzzbin/gcc /tmp/fuzzbin/g++
export PKG_CONFIG_PATH=$P/lib/pkgconfig:$P/lib64/pkgconfig PATH=/tmp/fuzzbin:$PATH
export CC=clang CXX=clang++
export CFLAGS="-g -I$P/include -DHAS_SCREEN=0 -DMESHTASTIC_EXCLUDE_SCREEN=1 -Wno-narrowing -Wno-c++11-narrowing -fsanitize=fuzzer-no-link,address -include math.h"
export CXXFLAGS="$CFLAGS"
export SANITIZER_FLAGS="-fsanitize=address" LIB_FUZZING_ENGINE="-fsanitize=fuzzer"
export STATIC_LIBS="$(pkg-config --libs --static libulfius openssl libgpiod yaml-cpp jsoncpp bluez --silence-errors)"
export TARGET_CC=clang TARGET_CXX=clang++ TARGET_LD=clang++ TARGET_AR=ar TARGET_AS=as TARGET_OBJCOPY=objcopy TARGET_RANLIB=ranlib
export PLATFORMIO_WORKSPACE_DIR="$WORK"
export PLATFORMIO_EXTRA_SCRIPTS="pre:/tmp/fuzz-pre.py
post:/tmp/fuzz-post.py"
python -m platformio run -e native >/dev/null 2>&1 || true
python -m platformio run -e native 2>&1 | tail -3

# --- run ---------------------------------------------------------------------
export LD_LIBRARY_PATH=$P/lib:$P/lib64
BIN="$WORK/build/native/meshtasticd"
[ -f "$BIN" ] || BIN="$WORK/build/native/program"  # 2.7.x names it "program"
# Single-core pinning: forces deterministic interleavings (no true parallel
# slack for races to hide in) — closest we can get to a C6 on Linux. Combined
# with the instrumented Lock + per-input alarm, wedge-class bugs abort instead
# of passing silently.
TASKSET=""
command -v taskset >/dev/null && TASKSET="taskset -c 0"
$TASKSET "$BIN" /tmp/corpus/* 2>&1 | tail -15
