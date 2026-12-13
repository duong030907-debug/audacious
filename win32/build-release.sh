#!/usr/bin/env bash
# Build a clean, relocatable Qt6 Windows distribution from matching sources.
set -euo pipefail
[[ ${MSYSTEM:-} == UCRT64 ]] || { echo "Run in MSYS2 UCRT64" >&2; exit 1; }
root=$(cd "$(dirname "$0")/.." && pwd)
plugins=$(cd "${1:?Usage: bash win32/build-release.sh /path/to/audacious-plugins}" && pwd)
out="$root/build-windows-release"
stage="$out/audacious"
mkdir -p "$out"
[[ ! -e "$stage" ]] || { echo "Remove or rename $stage before rebuilding" >&2; exit 1; }
mkdir -p "$stage"
export PATH="$stage/bin:$PATH"
export PKG_CONFIG_PATH="$stage/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
stamp=$(git -C "$root" rev-parse --short HEAD)
common=(--buildtype=release --prefix="$(cygpath -m "$stage")" --libdir=lib --bindir=bin -Dqt=true -Dqt5=false -Dgtk=false -Ddbus=false)
meson setup "$out/core" "$root" "${common[@]}" -Dwindows_smtc=enabled -Dbuildstamp="$stamp"
meson compile -C "$out/core"
meson install -C "$out/core"
meson setup "$out/plugins" "$plugins" "${common[@]}"
meson compile -C "$out/plugins"
meson install -C "$out/plugins"
# Qt plugins are dynamically loaded, so deploy them explicitly.
for kind in platforms imageformats styles iconengines tls; do
    if [[ -d /ucrt64/share/qt6/plugins/$kind ]]; then
        mkdir -p "$stage/bin/$kind"
        cp /ucrt64/share/qt6/plugins/"$kind"/*.dll "$stage/bin/$kind/"
    fi
done
# Resolve transitive PE imports for all executables and plugins.
declare -A seen
while :; do
    added=0
    while IFS= read -r -d '' binary; do
        [[ ${seen["$binary"]:-} ]] && continue
        seen["$binary"]=1
        while IFS= read -r dll; do
            [[ -f "$stage/bin/$dll" ]] && continue
            for dir in /ucrt64/bin /c/libs/bin; do
                if [[ -f "$dir/$dll" ]]; then
                    cp "$dir/$dll" "$stage/bin/"
                    added=1
                    break
                fi
            done
        done < <(objdump -p "$binary" | awk '/DLL Name:/ {print $3}')
    done < <(find "$stage" -type f \( -iname '*.dll' -o -iname '*.exe' \) -print0)
    [[ $added == 1 ]] || break
done
[[ -f "$stage/bin/platforms/qwindows.dll" ]] || { echo "Missing Qt Windows platform plugin" >&2; exit 1; }
[[ -f "$stage/lib/audacious/General/qtui.dll" ]] || { echo "Missing Qt interface plugin" >&2; exit 1; }
cp "$root/COPYING" "$stage/README.txt"
printf 'Core: %s\nPlugins: %s\n' "$(git -C "$root" rev-parse HEAD)" "$(git -C "$plugins" rev-parse HEAD)" > "$stage/BUILD.txt"
# The upstream NSIS template expects a staged bin/lib/share tree.
sed -e "s|C:\\\\aud-win32|$(cygpath -m "$stage")|" -e "s|@PACKAGE_VERSION@|4.7-devel-$stamp|" -e "s|..\\\\images\\\\audacious.ico|$(cygpath -m "$root/images/audacious.ico")|g" "$root/win32/audacious.nsi.in" > "$out/audacious.nsi"
(cd "$out" && zip -qr "audacious-$stamp-win32.zip" audacious)
if command -v makensis >/dev/null; then
    (cd "$out" && makensis audacious.nsi)
else
    echo "NSIS not found; portable ZIP created. Install NSIS to build installer."
fi
echo "Distribution: $out"
