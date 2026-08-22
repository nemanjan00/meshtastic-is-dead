#!/bin/sh
# Regenerate the nanopb C code for the UPSTREAM Meshtastic schema into
# src/ogpb/ — this is what the firmware parses RF packets with, so packets from
# newer nodes (new fields/types) keep decoding. Run after updating the
# `../protobufs` submodule:
#
#   cd protobufs && git pull && cd ../hackmesh && scripts/gen_og_proto.sh
#
# Uses the nanopb generator from the PlatformIO libdeps cache (the same version
# the firmware links). Options files (*.options) are picked up automatically
# from next to each .proto in the submodule.
set -e
cd "$(dirname "$0")/.."
NP=$(ls -d .pio/libdeps/*/Nanopb/generator/nanopb_generator.py 2>/dev/null | head -1)
if [ -z "$NP" ]; then
  echo "nanopb generator not found in .pio/libdeps — run 'pio run -e tlora-pager' once first" >&2
  exit 1
fi
# mesh.proto + its transitive imports (portnums/telemetry/... and atak, pulled
# in by module_config). Add new upstream protos here when mesh.proto grows them.
PROTOS="mesh channel config device_ui module_config portnums telemetry xmodem atak"
for f in $PROTOS; do
  python "$NP" --proto-path ../protobufs --output-dir src/ogpb "../protobufs/meshtastic/$f.proto"
done
echo "regenerated src/ogpb/meshtastic/ from $(git -C ../protobufs describe --tags 2>/dev/null || echo 'the protobufs submodule')"
