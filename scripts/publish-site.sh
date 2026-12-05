#!/usr/bin/env bash
# Puts the newest successful Windows build from GitHub Actions onto the install website.
# Does nothing when the website already offers that build, so it is safe to run on a timer.
set -euo pipefail

repo_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
site_dir="$repo_dir/site"
cd "$repo_dir"

run_id="$(gh run list --workflow build.yml --branch main --status success --limit 1 \
    --json databaseId --jq '.[0].databaseId')"

if [[ -z "$run_id" ]]; then
    echo "No successful build found." >&2
    exit 1
fi

if [[ "${1:-}" != "--force" && -f "$site_dir/version.json" ]] \
    && grep -q "\"runId\": $run_id\b" "$site_dir/version.json"; then
    echo "Website already offers build $run_id."
    exit 0
fi

work_dir="$(mktemp -d)"
trap 'rm -rf "$work_dir"' EXIT

gh run download "$run_id" --name CapsuleScope-Windows-VST3 --dir "$work_dir/artifact"

if [[ ! -f "$work_dir/artifact/CapsuleScope.vst3/Contents/x86_64-win/CapsuleScope.vst3" ]]; then
    echo "Build $run_id does not contain the plugin." >&2
    exit 1
fi

# Only the plugin folder goes into the zip, so it unpacks straight into the VST3 folder.
(cd "$work_dir/artifact" && python3 -m zipfile -c "$work_dir/CapsuleScope-Windows.zip" CapsuleScope.vst3)

gh run view "$run_id" --json headSha,displayTitle,updatedAt > "$work_dir/run.json"

python3 - "$work_dir" "$run_id" <<'EOF'
import hashlib, json, pathlib, sys

work_dir, run_id = pathlib.Path(sys.argv[1]), int(sys.argv[2])
run = json.loads((work_dir / "run.json").read_text())
zip_bytes = (work_dir / "CapsuleScope-Windows.zip").read_bytes()

(work_dir / "version.json").write_text(json.dumps({
    "runId": run_id,
    "commit": run["headSha"][:7],
    "title": run["displayTitle"],
    "builtAt": run["updatedAt"],
    "sha256": hashlib.sha256(zip_bytes).hexdigest(),
    "size": len(zip_bytes),
}, indent=2) + "\n")
EOF

# The zip goes first: version.json carries its checksum and must never be ahead of it.
mv "$work_dir/CapsuleScope-Windows.zip" "$site_dir/CapsuleScope-Windows.zip"
mv "$work_dir/version.json" "$site_dir/version.json"

echo "Website now offers build $run_id:"
cat "$site_dir/version.json"
