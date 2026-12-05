#!/usr/bin/env bash
# Puts a Windows build from GitHub Actions onto the install website.
#
#   publish-site.sh                 newest successful build of main; does nothing when the
#                                   website already offers it or is pinned (safe on a timer)
#   publish-site.sh --run <id>      pins the website to that build: the one that was tested
#   publish-site.sh --latest        removes the pin and offers the newest build again
#   publish-site.sh --force         publishes again even if nothing changed
#
#   --tested "<text>"               shown on the page as "Getestet mit", e.g. "FL Studio 2025, Windows 11"
set -euo pipefail

repo_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
site_dir="$repo_dir/site"
cd "$repo_dir"

run_id=""
pinned=false
unpin=false
force=false
tested=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --run)    run_id="${2:?--run needs a run id}"; pinned=true; shift 2 ;;
        --latest) unpin=true; shift ;;
        --force)  force=true; shift ;;
        --tested) tested="${2:?--tested needs a text}"; shift 2 ;;
        *)        echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

if [[ "$pinned" == true && "$unpin" == true ]]; then
    echo "--run and --latest cannot be combined." >&2
    exit 2
fi

manifest="$site_dir/version.json"

if [[ "$pinned" == false && "$unpin" == false && -f "$manifest" ]] && grep -q '"pinned": true' "$manifest"; then
    echo "Website is pinned to a tested build. Use --run <id> to change it or --latest to unpin."
    exit 0
fi

if [[ -z "$run_id" ]]; then
    run_id="$(gh run list --workflow build.yml --branch main --status success --limit 1 \
        --json databaseId --jq '.[0].databaseId')"
fi

if [[ -z "$run_id" ]]; then
    echo "No successful build found." >&2
    exit 1
fi

# On the timer (no options at all) an unchanged build is left alone.
if [[ "$force" == false && "$pinned" == false && "$unpin" == false && -z "$tested" && -f "$manifest" ]] \
    && grep -q "\"runId\": $run_id\b" "$manifest" && grep -q '"file":' "$manifest"; then
    echo "Website already offers build $run_id."
    exit 0
fi

work_dir="$(mktemp -d)"
trap 'rm -rf "$work_dir"' EXIT

gh run view "$run_id" --json headSha,displayTitle,updatedAt,conclusion > "$work_dir/run.json"

if ! grep -q '"conclusion":"success"' "$work_dir/run.json"; then
    echo "Build $run_id did not succeed." >&2
    exit 1
fi

gh run download "$run_id" --name CapsuleScope-Windows-VST3 --dir "$work_dir/artifact"

if [[ ! -f "$work_dir/artifact/CapsuleScope.vst3/Contents/x86_64-win/CapsuleScope.vst3" ]]; then
    echo "Build $run_id does not contain the plugin." >&2
    exit 1
fi

# Only the plugin folder goes into the zip, so it unpacks straight into the VST3 folder.
(cd "$work_dir/artifact" && python3 -m zipfile -c "$work_dir/plugin.zip" CapsuleScope.vst3)

# The version and the list of changes are those of the commit that was built.
head_sha="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["headSha"])' "$work_dir/run.json")"
git cat-file -e "$head_sha^{commit}" 2>/dev/null || git fetch --quiet origin "$head_sha" || true

if git cat-file -e "$head_sha^{commit}" 2>/dev/null; then
    git show "$head_sha:CMakeLists.txt" > "$work_dir/CMakeLists.txt"
    git log -5 --format=%s "$head_sha" > "$work_dir/changes.txt"
else
    cp CMakeLists.txt "$work_dir/CMakeLists.txt"
    : > "$work_dir/changes.txt"
fi

python3 - "$work_dir" "$run_id" "$pinned" "$tested" <<'EOF'
import hashlib, json, pathlib, re, sys

work_dir, run_id, pinned, tested = pathlib.Path(sys.argv[1]), int(sys.argv[2]), sys.argv[3] == "true", sys.argv[4]
run = json.loads((work_dir / "run.json").read_text())
zip_bytes = (work_dir / "plugin.zip").read_bytes()

version = re.search(r"project\(\s*CapsuleScope\s+VERSION\s+([0-9.]+)", (work_dir / "CMakeLists.txt").read_text()).group(1)
commit = run["headSha"][:7]
file_name = f"CapsuleScope-{version}-{commit}-Windows-x64.zip"

manifest = {
    "version": version,
    "runId": run_id,
    "commit": commit,
    "title": run["displayTitle"],
    "builtAt": run["updatedAt"],
    "file": file_name,
    "sha256": hashlib.sha256(zip_bytes).hexdigest(),
    "size": len(zip_bytes),
    "pinned": pinned,
    "changes": (work_dir / "changes.txt").read_text().splitlines(),
}

if tested:
    manifest["testedWith"] = tested

(work_dir / "version.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
(work_dir / "file-name").write_text(file_name)
EOF

file_name="$(cat "$work_dir/file-name")"

# The zip goes first: version.json carries its name and checksum and must never be ahead of it.
mv "$work_dir/plugin.zip" "$site_dir/$file_name"
mv "$work_dir/version.json" "$manifest"

# Builds the website no longer offers.
find "$site_dir" -maxdepth 1 -name 'CapsuleScope-*.zip' ! -name "$file_name" -delete

echo "Website now offers build $run_id:"
cat "$manifest"
