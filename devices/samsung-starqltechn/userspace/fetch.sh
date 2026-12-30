#!/bin/sh
# Download userspace/sources.txt into <dir>, each checked against its sha512;
# a file already there and matching is not downloaded again. Runs on the
# build host (layer.sh calls it before building them in the phone's root).
#
#   devices/samsung-starqltechn/userspace/fetch.sh <dir>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
dir=${1:?directory}
mkdir -p "$dir"

# matches FILE SUM: SUM as in sources.txt
matches() {
	case $2 in
	tar:*) { gzip -dc "$1" 2> /dev/null || bzip2 -dc "$1"; } | sha512sum | grep -q "^${2#tar:} " ;;
	*) echo "$2  $1" | sha512sum -c --status ;;
	esac
}

grep -v '^#' "$here/sources.txt" | while read -r name url sum; do
	[ -n "$name" ] || continue
	if [ -f "$dir/$name" ] && matches "$dir/$name" "$sum"; then
		continue
	fi
	curl -sSL --fail -o "$dir/$name.part" "$url"
	matches "$dir/$name.part" "$sum" ||
		{ rm -f "$dir/$name.part"; echo "fetch: $name does not match its sha512" >&2; exit 1; }
	mv "$dir/$name.part" "$dir/$name"
	echo "fetch: $name"
done
