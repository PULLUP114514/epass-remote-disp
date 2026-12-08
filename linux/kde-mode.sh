#!/bin/sh
set -eu
command -v kscreen-doctor >/dev/null || exit 0
command -v jq >/dev/null || { echo 'KDE 副屏模式设置需要 jq' >&2; exit 1; }
outputs() {
    kscreen-doctor -j | jq -ce '[.outputs[] | select(.name | startswith("Virtual-virtual-xdp-kde-"))]'
}
if [ "$1" = snapshot ]; then outputs; exit; fi
read -r previous
current=$(outputs)
name=$(echo "$current" | jq -r --argjson prev "$previous" '([.[].name] - [$prev[].name]) | if length == 1 then .[0] else empty end')
[ -n "$name" ] || exit 0
width=$1 height=$2
number=$(echo "$current" | jq -r --arg n "$name" '.[] | select(.name==$n) | .id')
prefix=output.$number
mode() {
    jq -r --arg name "$name" --argjson w "$width" --argjson h "$height" '.[] | select(.name==$name) | .modes[] | select(.size.width==$w and .size.height==$h and (.refreshRate-60|fabs)<0.5) | .id' | head -n1
}
id=$(echo "$current" | mode)
if [ -z "$id" ]; then
    kscreen-doctor "$prefix.addCustomMode.$width.$height.60000.reduced"
    id=$(outputs | mode)
fi
[ -n "$id" ] || { echo 'KDE 未接受副屏原生模式' >&2; exit 1; }
kscreen-doctor "$prefix.mode.$id" "$prefix.scale.1"
outputs | jq -e --arg n "$name" --arg m "$id" 'any(.[]; .name==$n and .currentModeId==$m)' >/dev/null
