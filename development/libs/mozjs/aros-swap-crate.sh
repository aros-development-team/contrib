#!/bin/sh
# aros-swap-crate.sh <vendored crate directory> <AROS crate directory>
#
# SpiderMonkey builds its Rust code from the crates vendored in its source
# tree (third_party/rust), which know nothing about AROS. This puts the
# AROS-patched crate from the tree's crate store in place of a vendored one.
# The copy keeps the vendored crate's version number and package checksum, so
# the vendored Cargo.lock stays valid; the list of file checksums is emptied
# (cargo then does not verify the files).
set -e
VENDORED=$1
AROSCRATE=$2

[ -f "$VENDORED/.aros-crate" ] && exit 0

PKG=$(sed -n 's/.*"package":"\([0-9a-f]*\)".*/\1/p' "$VENDORED/.cargo-checksum.json")
VER=$(sed -n 's/^version = "\(.*\)"/\1/p' "$VENDORED/Cargo.toml" | head -n 1)
[ -n "$PKG" ] && [ -n "$VER" ] || { echo "aros-swap-crate: cannot read $VENDORED" >&2; exit 1; }

rm -rf "$VENDORED"
cp -r "$AROSCRATE" "$VENDORED"
rm -f "$VENDORED/Cargo.lock" "$VENDORED/Cargo.toml.orig"
# the crate's own version (the first one in the manifest) ...
# ... and, where it depends on libc, any 0.2 release will do: the libc that
# is swapped in carries the vendored (older) number as well.
# (awk: "sed -i" differs between GNU and BSD)
awk -v ver="$VER" '
    /^version = / && !done { print "version = \"" ver "\""; done = 1; libc = 0; next }
    /^version = / && libc  { print "version = \"0.2\""; libc = 0; next }
    { libc = /dependencies\.libc\]$/; print }
' "$VENDORED/Cargo.toml" > "$VENDORED/Cargo.toml.new"
mv "$VENDORED/Cargo.toml.new" "$VENDORED/Cargo.toml"
printf '{"files":{},"package":"%s"}\n' "$PKG" > "$VENDORED/.cargo-checksum.json"
basename "$AROSCRATE" > "$VENDORED/.aros-crate"
