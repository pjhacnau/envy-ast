#!/usr/bin/env bash
# ==============================================================================
#  build_linux_release.sh - the Linux x86-64 release package, the counterpart
#  of Build-WindowsRelease.ps1.
#
#      Release/build_linux_release.sh           build, run the corpus, package
#      Release/build_linux_release.sh notest    skip the corpus: for packaging
#                                               iterations, never a release
#
#  Builds both executables in Release through build_linux.sh, checks that the
#  analyser reports the product version and was built from an unmodified
#  commit, and assembles both programs, the rule catalogs, profiles, PDF fonts,
#  Clang resource headers, licences and notices into
#      Release/linux/envy-ast-<version>-linux-x64.tar.gz
#      Release/linux/envy-ast-<version>-linux-x64.tar.gz.sha256
#  The archive holds one directory of the same name. The C++ runtime is linked
#  in, so glibc is the only system library whose version matters: the script
#  prints the newest glibc symbol version each executable needs, which is the
#  oldest system the package runs on.
# ------------------------------------------------------------------------------
#  Change history:
#  Date        | Author             | Description            | Issue, PR |
#  10.12.2026    Iaroslav Zaikin      Draft
# ==============================================================================
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(dirname "$HERE")"

TESTS=()
case "${1:-}" in
    "") ;;
    notest) TESTS=(notest) ;;
    *) echo "Usage: Release/build_linux_release.sh [notest]" >&2; exit 2 ;;
esac

# The product version is written once, in the analyser's project() line.
VERSION="$(sed -n 's/^[[:space:]]*VERSION[[:space:]]\+\([0-9]\+\.[0-9]\+\.[0-9]\+\).*/\1/p' \
               "$ROOT/Development/cli/CMakeLists.txt" | head -n 1)"
if [ -z "$VERSION" ]; then
    echo "Could not read the product version from Development/cli/CMakeLists.txt" >&2
    exit 1
fi

NAME="envy-ast-$VERSION-linux-x64"
OUT="$HERE/linux"
STAGE="$OUT/$NAME"
ARCHIVE="$OUT/$NAME.tar.gz"
CLI="$ROOT/Development/cli/build/linux/envy-ast"
UI="$ROOT/Development/gui/build/linux/envy-ast-ui"

"$ROOT/build_linux.sh" all Release ${TESTS[@]+"${TESTS[@]}"}

INFO="$("$CLI" --version)"
echo "$INFO"
if ! grep -qx "envy-ast $VERSION" <<<"$INFO"; then
    echo "The analyser does not report the expected version $VERSION." >&2
    exit 1
fi
if grep -q "(modified)" <<<"$INFO"; then
    echo "The analyser was built from a modified tree; a release is built from a clean commit." >&2
    exit 1
fi

CLANG_MAJOR="$(sed -n 's/^Clang\/LLVM \([0-9]\+\)\..*/\1/p' <<<"$INFO")"
RESOURCE="$ROOT/Development/third_party/clang/lib/clang/$CLANG_MAJOR"
if [ -z "$CLANG_MAJOR" ] || [ ! -f "$RESOURCE/include/stdarg.h" ]; then
    echo "Clang resource headers not found under $RESOURCE" >&2
    exit 1
fi

rm -rf "$STAGE" "$ARCHIVE" "$ARCHIVE.sha256"
mkdir -p "$STAGE"

cp "$CLI" "$UI" "$ROOT/Docs/Rules/rules.json" "$ROOT/Docs/Rules/rules_cpp.json" "$STAGE/"
strip --strip-unneeded "$STAGE/envy-ast" "$STAGE/envy-ast-ui"
cp -r  "$ROOT/Development/cli/build/linux/fonts" "$STAGE/fonts"
cp -r  "$ROOT/Docs/Profiles"                     "$STAGE/profiles"
cp -rL "$RESOURCE"                               "$STAGE/resource"
cp -r  "$HERE/notices"                           "$STAGE/notices"
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/README.md" "$STAGE/"

tar -C "$OUT" --owner=0 --group=0 --numeric-owner -czf "$ARCHIVE" "$NAME"
(cd "$OUT" && sha256sum "$NAME.tar.gz" > "$NAME.tar.gz.sha256")

for program in envy-ast envy-ast-ui; do
    needs="$(objdump -T "$STAGE/$program" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -n 1)"
    echo "$program needs ${needs:-no versioned glibc symbol}"
done
echo "Archive:  $ARCHIVE"
echo "SHA-256:  $(cut -d ' ' -f 1 "$ARCHIVE.sha256")"
