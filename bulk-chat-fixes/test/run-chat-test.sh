#!/bin/sh
# Usage: run-chat-test.sh FOSSIL STAGE
#
# Runs chat-test.mjs against the fossil binary FOSSIL. STAGE is the number
# of the last patch of the series built into FOSSIL, or 0 for none.
#
# Creates a new repository, serves it on the loopback interface and drives
# /chat in a headless Chromium. Needs chromium and node 22 or later on the
# PATH. Everything is written to a temporary directory, which also serves
# as HOME for fossil and Chromium, and is removed at the end.
if [ $# -ne 2 ]; then
  echo "Usage: $0 FOSSIL STAGE" >&2
  exit 2
fi
fossil=$1
stage=$2
here=$(dirname "$0")
work=$(mktemp -d) || exit 2
port=${CHAT_TEST_PORT:-8170}
devport=${CHAT_TEST_DEVTOOLS_PORT:-9370}
unset http_proxy HTTP_PROXY https_proxy HTTPS_PROXY all_proxy ALL_PROXY
export HOME=$work
export XDG_CONFIG_HOME=$work/.config
export XDG_CACHE_HOME=$work/.cache
export FOSSIL_HOME=$work
"$fossil" init "$work/chat.fossil" > "$work/init.out" 2>&1 || {
  cat "$work/init.out" >&2
  rm -rf "$work"
  exit 2
}
"$fossil" ui --nobrowser --port "$port" "$work/chat.fossil" \
  > "$work/server.out" 2>&1 &
server=$!
chromium --headless=new --no-sandbox --disable-gpu --no-first-run \
  --no-proxy-server --disable-crash-reporter --disable-breakpad \
  --user-data-dir="$work/chromium" --remote-debugging-port="$devport" \
  about:blank > "$work/chromium.out" 2>&1 &
browser=$!
node "$here/chat-test.mjs" "$devport" "http://127.0.0.1:$port" "$stage"
status=$?
kill "$browser" "$server" 2>/dev/null
# The server's /chat-poll handlers are separate processes.
pkill -f "ui --nobrowser --port $port $work/chat.fossil" 2>/dev/null
wait "$browser" "$server" 2>/dev/null
rm -rf "$work"
exit $status
