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

set -e
set +f
unset CDPATH GLOBIGNORE
shopt -s dotglob nullglob
shopt -u nocasematch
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
plan=()
retained=0
# Keep the launchers even if Config is removed from KEEP.
KEEP+=("$self" 'Config/Windows/Cleanup.cmd' 'Config/Mac/Cleanup.command')

# Return the protection status in retained. Only emit whole folders
# when every item below them can be moved.
scan() {
  local dir="$1" path item name rest expected keep has_kept=0
  local -a pending=()
  for path in "$dir"*; do
    name=${path##*/}
    keep=0
    for item in "${KEEP_ANYWHERE[@]}"; do
      if [[ "$name" == "$item" ]]; then keep=1; break; fi
    done
    for item in "${KEEP[@]}"; do
      if [[ "$item" == "$path" ]]; then keep=1; break; fi
      if [[ "$item" == "$dir"* ]]; then
        rest=${item#"$dir"}
        expected="$dir${rest%%/*}"
        if [[ "$expected" != "$path" && "$path" -ef "$expected" ]]; then
          fail "Check the capitalization of the protected path: $expected"
        fi
      fi
    done
    if [[ $keep == 1 ]]; then has_kept=1; continue; fi
    [[ ! -L "$path" ]] || fail "Cannot safely inspect a symbolic link: $path"
    if [[ -d "$path" ]]; then
      [[ -r "$path" && -x "$path" ]] || fail "Cannot access folder: $path"
      scan "$path/"
      if [[ $retained == 1 ]]; then has_kept=1; continue; fi
    fi
    pending+=("$path")
  done
  if [[ $has_kept == 1 || -z "$dir" ]]; then
    plan+=("${pending[@]}")
  fi
  retained=$has_kept
}

trash_one() {
  /usr/bin/osascript -l JavaScript - "$1" <<'JS'
ObjC.import('Foundation')
function run(args) {
  var url = $.NSURL.fileURLWithPath(args[0])
  var error = Ref()
  if (!$.NSFileManager.defaultManager.trashItemAtURLResultingItemURLError(url, null, error))
    throw Error(ObjC.unwrap(error[0].localizedDescription))
}
JS
}

main() {
  [[ "$root" != / && "$root" != "$HOME" && -f "$self" && ! -L "$self" ]] || fail 'Check the target folder.'
  for item in "${KEEP[@]}"; do
    case "/$item/" in *//*|*/./*|*/../*) fail "Invalid path: $item";; esac
  done
  scan ''


  [[ ${#plan[@]} -gt 0 ]] || { echo 'Nothing to clean up.'; return; }
  printf 'Target folder: %q\nMove these items and all their contents to the Trash:\n' "$root"
  printf '  %q\n' "${plan[@]}"
  read -r -p 'Type YES to continue: ' reply || return 0
  [[ "$reply" == YES ]] || { echo 'Canceled.'; return; }
  # Recheck the tree in case it changed while waiting for confirmation.
  preview=("${plan[@]}")
  plan=()
  scan ''
  [[ ${#plan[@]} == ${#preview[@]} ]] || fail 'The cleanup list changed. Run again.'
  for i in "${!plan[@]}"; do
    [[ "${plan[i]}" == "${preview[i]}" ]] || fail 'The cleanup list changed. Run again.'
  done
  for path in "${plan[@]}"; do
    trash_one "$root/$path" || fail "Failed to move $path"
  done
  echo 'Done.'
}
main "$@"
