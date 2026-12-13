#!/usr/bin/env bash
# Prove that the delivered AdrenoMetal patch reproduces the declared component
# HEAD tree, not merely that git apply --check accepts it.
#
# Uses a temporary detached worktree of the component repository. The component
# branch and the user's component worktree are never checked out or modified.
set -euo pipefail

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
REPO=${ADRENO_METAL_REPO:-"$ROOT/components/AdrenoMetal"}
BASE=${ADRENO_METAL_BASE:-b25e48e51dfdf4b3889ede6e701ab7dd59929a03}
HEAD_COMMIT=${ADRENO_METAL_HEAD:-2b49dd4ffc129786895416a426a147bfd9624cd7}
PATCH=${ADRENO_METAL_PATCH:-"$ROOT/metal/patches/adreno-metal-yudi-a730.patch"}
TMP=$(mktemp -d "$ROOT/build/yudi-gpu-metal/patch-tree.XXXXXX")
WT="$TMP/tree"

cleanup() {
    if [ -d "$WT" ]; then
        git -C "$REPO" worktree remove --force "$WT" >/dev/null 2>&1 || true
    fi
    rm -rf "$TMP"
    git -C "$REPO" worktree prune >/dev/null 2>&1 || true
}
trap cleanup EXIT

for value in "$REPO" "$PATCH"; do
    [ -e "$value" ] || { echo "FAIL missing: $value" >&2; exit 2; }
done
git -C "$REPO" rev-parse --verify "$BASE^{commit}" >/dev/null
git -C "$REPO" rev-parse --verify "$HEAD_COMMIT^{commit}" >/dev/null

BASE_FULL=$(git -C "$REPO" rev-parse "$BASE^{commit}")
HEAD_FULL=$(git -C "$REPO" rev-parse "$HEAD_COMMIT^{commit}")
BASE_TREE=$(git -C "$REPO" rev-parse "$BASE_FULL^{tree}")
HEAD_TREE=$(git -C "$REPO" rev-parse "$HEAD_FULL^{tree}")
PATCH_SHA=$(sha256sum "$PATCH" | awk '{print $1}')

echo "patch:      $PATCH"
echo "patch sha256: $PATCH_SHA"
echo "base:       $BASE_FULL (tree $BASE_TREE)"
echo "component:  $HEAD_FULL (tree $HEAD_TREE)"
echo "date:       $(date -Is)"

git -C "$REPO" worktree add --detach "$WT" "$BASE_FULL" >/dev/null
echo "\$ git -C <tmp> apply --check $PATCH"
git -C "$WT" apply --check "$PATCH"
echo "APPLY_CHECK_OK"
echo "\$ git -C <tmp> apply $PATCH"
git -C "$WT" apply "$PATCH"
# New files are untracked after git apply. Stage them only in this temporary
# worktree so write-tree/diff cover additions, modifications and deletions.
git -C "$WT" add -A

ACTUAL_TREE=$(git -C "$WT" write-tree)
echo "applied tree: $ACTUAL_TREE"
echo "\$ git -C <tmp> diff --cached --exit-code $HEAD_FULL"
git -C "$WT" diff --cached --exit-code "$HEAD_FULL"
echo "INDEX_DIFF_EMPTY"
echo "\$ git -C <tmp> diff --exit-code $HEAD_FULL"
git -C "$WT" diff --exit-code "$HEAD_FULL"
echo "WORKTREE_DIFF_EMPTY"

if [ "$ACTUAL_TREE" != "$HEAD_TREE" ]; then
    echo "FAIL tree mismatch: applied $ACTUAL_TREE != component $HEAD_TREE" >&2
    exit 1
fi
echo "PASS patch-tree: applied tree $ACTUAL_TREE equals $HEAD_FULL"

if git -C "$REPO" diff "$BASE_FULL..$HEAD_FULL" | cmp -s - "$PATCH"; then
    echo "PASS patch-bytes: patch is byte-identical to git diff $BASE_FULL..$HEAD_FULL"
else
    echo "NOTE patch-bytes: patch differs from the raw base..HEAD diff, but the applied tree matches"
fi
