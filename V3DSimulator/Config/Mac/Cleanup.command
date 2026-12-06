#!/bin/bash
# Protect these exact names at every depth, including entire .git directories.
KEEP_ANYWHERE=('.git' '.gitignore' '.gitattributes')
# KEEP: Enter one relative path per line. Folders include all contents.
KEEP=(
  'Build'
  'Config'
  'Content'
  'Plugins/glTFRuntime'
  'Plugins/ShaderLibrary/Content'
  'Plugins/V3DRuntime/Content'
  'V3DSimulator.png'
)

set -eo pipefail
set +f
unset CDPATH GLOBIGNORE
shopt -s dotglob nullglob
shopt -u nocasematch

SEP=$'\x1f'
fail() { printf 'Stopped: %s\n' "$1" >&2; exit 1; }

# Resolve the project from the script location, regardless of the launch directory.
self=${0##*/}
[[ ! -L "$0" ]] || fail 'Cannot run through a symbolic link.'
cd -P -- "$(dirname -- "$0")"
script_dir=$PWD
case "$script_dir" in
  */Config/Mac) ;;
  *) fail 'Place this script in Config/Mac under the project root.' ;;
esac
cd -P ../..
root=$PWD
self="${script_dir#"$root"/}/$self"

# Keep the launchers even if Config is removed from KEEP.
KEEP+=("$self" 'Config/Windows/Cleanup.cmd' 'Config/Mac/Cleanup.command')

KEEP_ANYWHERE_SET="$SEP"
KEEP_SET="$SEP"
KEEP_ANCESTORS="$SEP"
plan=()
retained=0

build_indexes() {
  local item ancestor
  for item in "${KEEP_ANYWHERE[@]}"; do
    KEEP_ANYWHERE_SET+="$item$SEP"
  done
  for item in "${KEEP[@]}"; do
    case "/$item/" in *//*|*/./*|*/../*) fail "Invalid path: $item" ;; esac
    [[ "$KEEP_SET" == *"$SEP$item$SEP"* ]] || KEEP_SET+="$item$SEP"
    ancestor="$item"
    while [[ "$ancestor" == */* ]]; do
      ancestor=${ancestor%/*}
      [[ "$KEEP_ANCESTORS" == *"$SEP$ancestor$SEP"* ]] && break
      KEEP_ANCESTORS+="$ancestor$SEP"
    done
  done
}

# Return the protection status in retained. Only emit whole folders
# when every item below them can be moved.
scan() {
  local dir="$1" check_keep="$2"
  local path item name rest expected child_check has_kept=0
  local -a pending=() dir_expected=()

  if [[ $check_keep -eq 1 ]]; then
    local seen="$SEP"
    for item in "${KEEP[@]}"; do
      if [[ "$item" == "$dir"* ]]; then
        rest=${item#"$dir"}
        expected="$dir${rest%%/*}"
        if [[ "$seen" != *"$SEP$expected$SEP"* ]]; then
          seen+="$expected$SEP"
          dir_expected+=("$expected")
        fi
      fi
    done
  fi

  for path in "$dir"*; do
    name=${path##*/}
    if [[ "$KEEP_ANYWHERE_SET" == *"$SEP$name$SEP"* ]]; then
      has_kept=1
      continue
    fi
    if [[ $check_keep -eq 1 ]]; then
      if [[ "$KEEP_SET" == *"$SEP$path$SEP"* ]]; then
        has_kept=1
        continue
      fi
      if [[ ${#dir_expected[@]} -gt 0 ]]; then
        for expected in "${dir_expected[@]}"; do
          if [[ "$expected" != "$path" && "$path" -ef "$expected" ]]; then
            fail "Check the capitalization of the protected path: $expected"
          fi
        done
      fi
    fi
    [[ ! -L "$path" ]] || fail "Cannot safely inspect a symbolic link: $path"
    if [[ -d "$path" ]]; then
      [[ -r "$path" && -x "$path" ]] || fail "Cannot access folder: $path"
      child_check=0
      if [[ $check_keep -eq 1 && "$KEEP_ANCESTORS" == *"$SEP$path$SEP"* ]]; then
        child_check=1
      fi
      scan "$path/" "$child_check"
      if [[ $retained -eq 1 ]]; then has_kept=1; continue; fi
    fi
    pending+=("$path")
  done

  if [[ $has_kept -eq 1 || -z "$dir" ]]; then
    if [[ ${#pending[@]} -gt 0 ]]; then
      plan+=("${pending[@]}")
    fi
  fi
  retained=$has_kept
}

trash_all() {
  /usr/bin/osascript -l JavaScript - "$@" <<'JS'
ObjC.import('Foundation')
function run(args) {
  var fm = $.NSFileManager.defaultManager
  for (var i = 0; i < args.length; i++) {
    var url = $.NSURL.fileURLWithPath(args[i])
    var error = Ref()
    if (!fm.trashItemAtURLResultingItemURLError(url, null, error)) {
      throw Error(args[i] + ': ' + ObjC.unwrap(error[0].localizedDescription))
    }
  }
}
JS
}

main() {
  [[ "$root" != / && "$root" != "$HOME" && -f "$self" && ! -L "$self" ]] || fail 'Check the target folder.'
  build_indexes
  scan '' 1

  [[ ${#plan[@]} -gt 0 ]] || { echo 'Nothing to clean up.'; return; }
  printf 'Target folder: %q\nMove these items and all their contents to the Trash:\n' "$root"
  printf '  %q\n' "${plan[@]}"
  read -r -p 'Type y to continue: ' reply || return 0
  reply="${reply#"${reply%%[![:space:]]*}"}"
  reply="${reply%"${reply##*[![:space:]]}"}"
  case "$reply" in
    y|Y) ;;
    *) echo 'Canceled.'; return ;;
  esac

  # Recheck the tree in case it changed while waiting for confirmation.
  local -a preview=("${plan[@]}")
  plan=()
  scan '' 1
  [[ ${#plan[@]} -eq ${#preview[@]} ]] || fail 'The cleanup list changed. Run again.'
  local i
  for i in "${!plan[@]}"; do
    [[ "${plan[i]}" == "${preview[i]}" ]] || fail 'The cleanup list changed. Run again.'
  done

  local -a abs_plan=()
  local path
  for path in "${plan[@]}"; do
    abs_plan+=("$root/$path")
  done
  trash_all "${abs_plan[@]}" || fail 'Failed to move one or more items to the Trash.'
  echo 'Done.'
}

main "$@"
