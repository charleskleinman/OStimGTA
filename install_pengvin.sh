#!/usr/bin/env bash
# Run with the game closed. Requires git, g++, Python 3.11+, NumPy and Pillow.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

pengvin=${XDG_DATA_HOME:-$HOME/.local/share}/PengVIn
config=${XDG_CONFIG_HOME:-$HOME/.config}/PengVIn/config.toml
mods=${PENGVIN_MODS:-$(python3 - "$config" <<'PY'
import sys, tomllib
with open(sys.argv[1], 'rb') as f:
    print(tomllib.load(f)['title']['mods'])
PY
)}
[[ -d "$mods" && -n "$mods" ]] || { echo 'Set PENGVIN_MODS to the installed mods directory.' >&2; exit 1; }
if [[ -z "${PENGVIN_SDK_INCLUDE:-}" && -f "$pengvin/current/source/crates/pengvin-mod/include/pengvin_mod.h" ]]; then
    export PENGVIN_SDK_INCLUDE="$pengvin/current/source/crates/pengvin-mod/include"
fi
bash build_pengvin.sh

package=dist/pengvin/ostimgta
target=$mods/ostimgta
stage=$(mktemp -d "$mods/.ostimgta.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
if [[ ! -e "$target/OStimGTA" ]]; then
    # Only the base pack's conversion inputs, not the Skyrim plugin or scripts.
    ref=_ref/OStimNG
    revision=7741d7d5e58d939aab128d28ae200de1f2716b4c
    if [[ ! -d "$ref" ]]; then
        git init -q "$ref"
        git -C "$ref" remote add origin https://github.com/VersuchDrei/OStimNG.git
        git -C "$ref" fetch --depth=1 --filter=blob:none origin "$revision"
        git -C "$ref" sparse-checkout set --no-cone '/LICENSE' '/data/Interface/OStim/' \
            '/data/Interface/Ostim/' '/data/Interface/translations/' '/data/SKSE/Plugins/OStim/' \
            '/data/meshes/actors/character/animations/OStim/' '/data/Sound/fx/OStim/'
        git -C "$ref" checkout --detach "$revision"
    fi
    [[ $(git -C "$ref" rev-parse HEAD) == "$revision" ]] || { echo "Expected OStimNG $revision in $ref" >&2; exit 1; }
    export OPENBLAS_NUM_THREADS=1
    assets=$stage/OStimGTA
    python3 tools/convert_ostim.py --ref-data "$ref/data" --packs-dir '' --out-dir "$assets"
    python3 tools/bake_contacts.py --dist-dir "$assets" --report dist/pengvin/contacts.json
    python3 - <<'PY'
import json
with open('dist/pengvin/contacts.json') as f:
    report = json.load(f)
if not report['scenes'] or report['errors'] or report['missing_clip_speeds']:
    raise SystemExit('Incomplete base pack; see dist/pengvin/contacts.json')
PY
    install -m644 "$ref/LICENSE" "$assets/LICENSE.OStimNG"
    mkdir -p "$target"
    mv -T "$assets" "$target/OStimGTA"
else
    echo "Keeping existing packs in $target/OStimGTA"
fi
install -m755 "$package/libostimgta.so" "$stage/"
install -m644 "$package/mod.toml" LICENSE NOTICE.md "$stage/"
mv -f "$stage/libostimgta.so" "$stage/LICENSE" "$stage/NOTICE.md" "$target/"
mv -f "$stage/mod.toml" "$target/"
echo "Installed OStimGTA in $target"
