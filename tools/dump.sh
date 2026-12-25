#!/bin/bash
# Copy the user's Godot project to build/gproj (Godot writes into its project folder, so never run
# it on the original), strip the Steam extension, and dump every scene the port needs.
set -e
GAME="$1"; GODOT="$2"
mkdir -p build/dump/scenes
if [ ! -f build/gproj/project.godot ]; then
  cp -r "$GAME" build/gproj
  rm -rf build/gproj/addons/godotsteam
  : > build/gproj/.godot/extension_list.cfg
  sed -i '/^GlobalSteam=/d' build/gproj/project.godot
fi
cp tools/godot/dump.gd build/gproj/dump.gd
OUT=$(cygpath -w "$PWD/build/dump/scenes" 2>/dev/null || echo "$PWD/build/dump/scenes")
"$GODOT" --headless --path build/gproj --script res://dump.gd -- "$OUT" \
  res://scenes/main.tscn res://scenes/menu.tscn res://scenes/death.tscn res://scenes/heaven.tscn res://scenes/win.tscn \
  "res://instances/shell.tscn" "res://instances/shell ejection_player.tscn" \
  "res://instances/item_adrenaline.tscn" "res://instances/item_beer can.tscn" "res://instances/item_burner phone.tscn" \
  "res://instances/item_cigarettes.tscn" "res://instances/item_expired medicine.tscn" "res://instances/item_handcuffs.tscn" \
  "res://instances/item_handsaw.tscn" "res://instances/item_inverter.tscn" "res://instances/item_magnifying glass.tscn" \
  2>&1 | grep -E "^dumping" || true
# the game's own strings (English) for the dialogue line, from the user's localization files
cp tools/godot/strings.gd build/gproj/strings.gd
mkdir -p build/dump/data
STR=$(cygpath -w "$PWD/build/dump/data/text_EN.txt" 2>/dev/null || echo "$PWD/build/dump/data/text_EN.txt")
"$GODOT" --headless --path build/gproj --script res://strings.gd -- "$STR" EN 2>&1 | grep -E "^strings" || true
