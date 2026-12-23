#!/usr/bin/env bash
# release-sums.sh <tag>: writes the release's SHA256SUMS.txt over every package it holds now (release.yml: publish and the add-* jobs).
#
# Each package job adds its archives on its own, so no job has all of them: the sums come from the release itself, from the SHA-256
# GitHub keeps for every uploaded asset (an asset without one is downloaded and hashed). Two jobs that finish together can each write a
# list that misses the other's archive; so after writing, the job reads the list back and writes it again until it names every package
# the release holds. The job that uploads last therefore always leaves a complete list.
# Line format as before: "<hex> *<name>" (launcher update.rs sum_for).
set -euo pipefail
TAG="$1"
REPO="${GITHUB_REPOSITORY:?}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# the release by tag, drafts included (a draft is not found by releases/tags/<tag>)
release_json() {
  gh api "repos/$REPO/releases?per_page=100" --paginate -q ".[] | select(.tag_name == \"$TAG\")"
}

is_package() {
  case "$1" in *.zip|*.tar.gz|*.apk) return 0 ;; *) return 1 ;; esac
}

write_sums() {
  local json="$1" out="$work/SHA256SUMS.txt"
  : > "$out"
  while IFS=$'\t' read -r name digest; do
    is_package "$name" || continue
    local hex="${digest#sha256:}"
    if [ -z "$digest" ] || [ "$digest" = null ] || [ "$hex" = "$digest" ]; then
      gh release download "$TAG" -R "$REPO" -p "$name" -D "$work/dl" --clobber
      hex=$(sha256sum -b "$work/dl/$name" | cut -d' ' -f1)
      rm -f "$work/dl/$name"
    fi
    printf '%s *%s\n' "$hex" "$name" >> "$out"
  done < <(jq -r '.assets[] | [.name, (.digest // "null")] | @tsv' <<< "$json" | sort)
  test -s "$out" || { echo "::error::the release holds no packages"; exit 1; }
  gh release upload "$TAG" -R "$REPO" "$out" --clobber
  cat "$out"
}

for try in 1 2 3 4 5 6; do
  json=$(release_json)
  [ -n "$json" ] || { echo "::error::no release $TAG"; exit 1; }
  write_sums "$json"
  sleep 5
  json=$(release_json)
  want=$(jq -r '.assets[].name' <<< "$json" | while read -r n; do if is_package "$n"; then echo "$n"; fi; done | sort)
  have=$(gh release download "$TAG" -R "$REPO" -p SHA256SUMS.txt -O - | sed -E 's/^[0-9a-f]+ \*//' | sort)
  if [ "$want" = "$have" ]; then
    echo "SHA256SUMS.txt names all $(wc -l <<< "$want") packages"
    exit 0
  fi
  echo "SHA256SUMS.txt is behind the release's packages (try $try): writing it again"
done
echo "::error::SHA256SUMS.txt never caught up with the release's packages"
exit 1
