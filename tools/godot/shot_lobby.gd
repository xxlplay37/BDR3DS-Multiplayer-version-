extends SceneTree
# The original's multiplayer lobby (game v2.2.0) as its host sees it with a full table, for A/B against the port's.
#   godot --path build/gproj220 --resolution 960x540 --script res://shot_lobby.gd -- <out_dir>
var out := ""
var lob : Node
var n := 0
func _init():
	out = OS.get_cmdline_user_args()[0]
	lob = load("res://multiplayer/scenes/mp_lobby.tscn").instantiate()
	_strip(lob)
	get_root().add_child(lob)
func _strip(k : Node) -> void:
	if k.get_script(): k.set_script(null)
	if k is AnimationPlayer: k.autoplay = ""
	for c in k.get_children(): _strip(c)
func _show(alone : bool) -> void:
	for p in lob.find_children("*", "AnimationPlayer", true, false):
		if p.has_animation("intro1"):
			p.play("intro1"); p.seek(p.get_animation("intro1").length, true); p.pause()
	var h : Node = lob.get_node("ui/ui parent main/ui parent_lobby home")
	for i in 4:
		h.get_node("player name here %d" % i).text = ["YOU", "BOT ONE", "BOT TWO", "BOT THREE"][i] if not alone or i == 0 else ""
		h.get_node("lobby member list grid/grid_circle box%d/grid circle%d" % [i, i]).visible = not alone or i == 0
		if i: h.get_node("kick button%d" % i).visible = not alone
	h.get_node("host table").visible = false
	h.get_node("start game").visible = not alone
	for q in ["start game loading", "search for lobbies"]: h.get_node(q).visible = false
func _process(_d) -> bool:
	n += 1
	var m := lob.get_node("ui/ui parent main")
	if n == 3: _show(true)
	if n == 12: _shot("lobby_alone"); _show(false)
	if n == 22: _shot("lobby_full"); m.get_node("ui parent_lobby home").visible = false; m.get_node("ui parent_match customization").visible = true
	if n == 32: _shot("lobby_match"); return true
	return false
func _shot(s : String) -> void:
	get_root().get_texture().get_image().save_png(out.path_join(s + ".png"))
