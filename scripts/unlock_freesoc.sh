#!/usr/bin/env bash
# Unlock arlobot_freesoc: clear immutable flags, take ownership, make writable.
set -euo pipefail

TARGET="${1:-arlobot_freesoc}"

if [ ! -d "$TARGET" ]; then
    echo "error: '$TARGET' is not a directory (run from the repo root or pass a path)" >&2
    exit 1
fi

# 1. Clear immutable/append-only flags first — +i blocks chown/chmod even for root.
#    -f suppresses warnings on filesystems without attribute support (overlayfs, tmpfs).
sudo chattr -R -f -i -a "$TARGET"

# 2. Take ownership.
sudo chown -R "$(whoami)":"$(id -gn)" "$TARGET"

# 3. Make writable for the owner; capital X adds +x only to directories.
sudo chmod -R u+rwX "$TARGET"

# Verify: no immutable/append-only flags remain, and every path is owner-writable.
if command -v lsattr >/dev/null 2>&1; then
    remaining="$(lsattr -R "$TARGET" 2>/dev/null | awk 'NF > 1 && $1 ~ /[ia]/ { sub(/^[^ ]+ +/, ""); print }' | head -3)"
    if [ -n "$remaining" ]; then
        echo "warning: immutable/append-only flags still set on (at least) these paths:" >&2
        echo "$remaining" >&2
    fi
fi
not_writable="$(find "$TARGET" ! -perm -u+w | head -5)"
if [ -n "$not_writable" ]; then
    echo "warning: paths not owner-writable:" >&2
    echo "$not_writable" >&2
    exit 1
fi

echo "unlocked: $TARGET"
