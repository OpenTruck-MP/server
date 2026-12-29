#!/usr/bin/env bash
# Fetches a role list from a website into <layouts>/_roles_synced.txt. The server reads that file by itself when it changes.
#   roles_sync.sh <https url> <layouts folder> <token file>
# The token goes out as "Authorization: Bearer". Run it from cron, every minute is fine. If the site is down or answers
# with something else, the last list stays.
set -euo pipefail
[ $# -eq 3 ] || { sed -n '2,5p' "$0"; exit 2; }
url="$1" out="$2/_roles_synced.txt" token="$(tr -d '\r\n' < "$3")"
case "$url" in https://*|http://localhost:*) ;; *) echo "roles_sync: the url has to be https" >&2; exit 2 ;; esac
tmp="$(mktemp "$2/_roles_synced.XXXXXX")"
trap 'rm -f "$tmp"' EXIT
# the header comes from stdin, so the token isn't in the process list
printf 'Authorization: Bearer %s\n' "$token" | curl -fsS --max-time 15 --max-filesize 1000000 -H @- -o "$tmp" "$url"
[ "$(head -c 17 "$tmp")" = "# opentruck roles" ] || { echo "roles_sync: that's not a role list" >&2; exit 1; }
cmp -s "$tmp" "$out" && exit 0
chmod 644 "$tmp"
mv "$tmp" "$out"
