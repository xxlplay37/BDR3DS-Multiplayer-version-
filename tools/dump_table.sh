#!/bin/bash
# Optional, after tools/dump_update.sh (it uses that one's project): what the multiplayer table and its lobby are made
# of, for tools/pack_table.py. $1 = the update converted to a project, $2 = Godot 4.5 or newer.
set -e
PROJ="$1"; GODOT="$2"
W=build/gproj220; D=build/dumpmp
mkdir -p $D/scenes/embedded
cp tools/godot/{dump,strings,lobby_noise,table_outro}.gd $W/
full() { cygpath -m "$PWD/$1" 2>/dev/null || echo "$PWD/$1"; }
I=res://multiplayer/instances
"$GODOT" --headless --path $W --script res://dump.gd -- "$(full $D/scenes)" res://multiplayer/scenes/mp_main.tscn \
  $I/user_instance_main_1.tscn "$I/machine_item remover.tscn" $I/single_shell_instance.tscn \
  "$I/main hand instances/main_hand_instance_scene.tscn" \
  "$I/item instances/mp_item_"{adrenaline,beer,"burner phone",cigarettes,handsaw,"indicator remote",inverter,jammer,"magnifying glass"}.tscn \
  > $D/log.txt 2>&1 || true
grep -E "^dumping" $D/log.txt
"$GODOT" --headless --path $W --script res://strings.gd -- "$(full $D/text_EN.txt)" EN table "$(full "$PROJ")" > $D/log_text.txt 2>&1 || true
"$GODOT" --headless --path $W --script res://lobby_noise.gd -- "$(full $D/lobby_noise.bin)" > $D/log_noise.txt 2>&1 || true
# this one draws, so it needs a window
"$GODOT" --path $W --resolution 1536x1024 --script res://table_outro.gd -- "$(full $D/scenes/embedded/outro_view.png)" > $D/log_outro.txt 2>&1 || true
ls $D/text_EN.txt $D/lobby_noise.bin $D/scenes/embedded/outro_view.png
