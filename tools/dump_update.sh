#!/bin/bash
# Optional: the scenes the port takes from the game's v2.2.0 update, dumped over the v1.2.0 ones (run after
# tools/dump.sh). $1 = the update's unpacked package (.godot/imported and *.remap files inside), $2 = its
# project converted to text (project.godot, source textures), $3 = Godot 4.5 or newer (its models are in 4.3's format).
set -e
RAW="$1"; PROJ="$2"; GODOT="$3"
W=build/gproj220
if [ ! -f $W/project.godot ]; then
  rm -rf $W
  cp -r "$RAW" $W
  rm -f $W/project.binary $W/.godot/extension_list.cfg
  # no autoloads: they need the Steam extension, and nothing dumped here depends on them
  printf 'config_version=5\n\n[application]\nconfig/name="update"\nconfig/features=PackedStringArray("4.1")\n\n[display]\nwindow/size/viewport_width=960\nwindow/size/viewport_height=540\n\n' > $W/project.godot
  sed -n '/^\[internationalization\]/,/^\[[^i]/p' "$PROJ/project.godot" | sed '$d' >> $W/project.godot
fi
cp tools/godot/dump.gd $W/dump.gd
mkdir -p build/dump220/scenes
OUT=$(cygpath -w "$PWD/build/dump220/scenes" 2>/dev/null || echo "$PWD/build/dump220/scenes")
"$GODOT" --headless --path $W --script res://dump.gd -- "$OUT" \
  res://scenes/heaven.tscn res://scenes/menu.tscn res://scenes/main.tscn > build/dump220/log.txt 2>&1 || true
grep -E "^dumping" build/dump220/log.txt
