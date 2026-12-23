#!/usr/bin/env bash
# Lock arlobot_freesoc: root-owned, read-only for everyone else, immutable.
set -euo pipefail

TARGET="${1:-arlobot_freesoc}"

if [ ! -d "$TARGET" ]; then
    echo "error: '$TARGET' is not a directory (run from the repo root or pass a path)" >&2
    exit 1
fi

# 1. Clear immutable flags first so chown/chmod can operate.
sudo chattr -R -f -i -a "$TARGET"

# 2. Hand the tree back to root.
sudo chown -R root:root "$TARGET"

# 3. Remove all write bits; keep everything readable/traversable (capital X adds
#    +x only to directories) so the tree stays browsable while locked.
sudo chmod -R a-w,go+rX "$TARGET"

# 4. Set immutable so nothing (not even root) modifies it until unlocked.
sudo chattr -R -f +i "$TARGET"

# Verify via sudo: the locked tree may not be traversable by the calling user.
not_root="$(sudo find "$TARGET" \! -user root | head -5)"
if [ -n "$not_root" ]; then
    echo "warning: paths not owned by root:" >&2
    echo "$not_root" >&2
    exit 1
fi
writable="$(sudo find "$TARGET" \( -perm -u+w -o -perm -g+w -o -perm -o+w \) | head -5)"
if [ -n "$writable" ]; then
    echo "warning: writable paths remain:" >&2
    echo "$writable" >&2
    exit 1
fi
if command -v lsattr >/dev/null 2>&1; then
    missing="$(sudo lsattr -R "$TARGET" 2>/dev/null | awk 'NF > 1 && $1 !~ /i/ { sub(/^[^ ]+ +/, ""); print }' | head -3)"
    if [ -n "$missing" ]; then
        echo "note: immutable flag not set on (at least) these paths — normal if the filesystem lacks attribute support:" >&2
        echo "$missing" >&2
    fi
fi

echo "locked: $TARGET"
