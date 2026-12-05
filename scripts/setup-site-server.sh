#!/usr/bin/env bash
# Installs and starts the install website and its update timer for the current user.
# Expects the repository at ~/FruityPlugin and a logged-in `gh`.
set -euo pipefail

repo_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
unit_dir="$HOME/.config/systemd/user"

mkdir -p "$unit_dir"
for unit in capsulescope-site.service capsulescope-publish.service capsulescope-publish.timer; do
    ln -sf "$repo_dir/deploy/$unit" "$unit_dir/$unit"
done

"$repo_dir/scripts/publish-site.sh"

systemctl --user daemon-reload
systemctl --user enable --now capsulescope-site.service capsulescope-publish.timer
