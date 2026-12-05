#!/usr/bin/env bash
# Publishes a plugin release on soundplugin.org. Made to be copied into a
# plugin's repository and called from its CI, or run by hand.
#
#   SOUNDPLUGIN_TOKEN=... publish-release.sh <plugin> <version> <notes-file> <platform>/<format>=<zip>...
#
#   publish-release.sh capsulescope 1.2.0 notes.txt windows/vst3=dist/CapsuleScope-Windows.zip
#
# <notes-file> has one change per line. Platforms: windows, macos, linux.
# Formats: vst3, au, clap. A version can be published once and never changes.
set -euo pipefail

site=${SOUNDPLUGIN_SITE:-https://soundplugin.org}
: "${SOUNDPLUGIN_TOKEN:?set SOUNDPLUGIN_TOKEN to the upload token of this plugin}"

if [ $# -lt 4 ]; then
	sed -n '2,11p' "$0" | sed 's/^# \{0,1\}//' >&2
	exit 2
fi
plugin=$1
version=$2
notes_file=$3
shift 3

api="$site/api/releases/$plugin/$version"

# call <curl arguments...>: prints the answer, fails on an error status.
call() {
	local body status
	body=$(mktemp)
	status=$(curl --silent --show-error --output "$body" --write-out '%{http_code}' \
		--header "Authorization: Bearer $SOUNDPLUGIN_TOKEN" "$@")
	cat "$body"
	echo
	rm -f "$body"
	[ "$status" -ge 200 ] && [ "$status" -lt 300 ]
}

for item in "$@"; do
	target=${item%%=*}
	file=${item#*=}
	[ -f "$file" ] || {
		echo "publish-release: $file does not exist" >&2
		exit 1
	}
	echo "Uploading $file as $target"
	call --request PUT --header 'Content-Type: application/zip' --upload-file "$file" "$api/$target"
done

# Turn the lines of the notes file into a JSON list.
notes=$(python3 -c 'import json, sys; print(json.dumps({"notes": [l.strip() for l in open(sys.argv[1], encoding="utf-8") if l.strip()]}))' "$notes_file")

echo "Publishing $plugin $version"
call --request POST --header 'Content-Type: application/json' --data "$notes" "$api/publish"
