extends SceneTree
# The original's in-game players' menu (game v2.2.0) as the host sees it, plain and asking, for A/B against the port's.
#   godot --path build/gproj220 --resolution 960x540 --script res://shot_menu.gd -- <out_dir>
var out := ""
var ui : Node
var n := 0
func _init():
	out = OS.get_cmdline_user_args()[0]
	var root : Node = load("res://multiplayer/scenes/mp_main.tscn").instantiate()
	ui = root.get_node("main ui/in game lobby ui")
	ui.get_parent().remove_child(ui)
	_strip(ui)
	var bg := ColorRect.new()
	bg.color = Color(.25, .2, .15)
	bg.size = Vector2(4000, 4000)
	get_root().add_child(bg)
	get_root().add_child(ui)
	ui.visible = true
	for i in 4:
		var s : Node = ui.get_node("user info segment%d" % i)
		s.visible = true
		s.get_node("user name").text = ["YOU", "BOT ONE", "BOT TWO", "BOT THREE"][i]
		s.get_node("user type").text = "HOST" if i == 0 else "GAMBLER"
		for c in s.get_children(): if c.name.contains("kick") and i == 0: c.visible = false
	_ask(false)
func _ask(on : bool) -> void:
	for k in ["are you sure you want to disconnect", "button yes label", "button no label"]: ui.get_node(k).visible = on
	for k in ["button continue label", "button disconnect label"]: ui.get_node(k).visible = not on
func _strip(k : Node) -> void:
	if k.get_script(): k.set_script(null)
	for c in k.get_children(): _strip(c)
func _process(_d) -> bool:
	n += 1
	if n == 10: _shot("menu"); _ask(true)
	if n == 20: _shot("menu_ask"); return true
	return false
func _shot(s : String) -> void:
	get_root().get_texture().get_image().save_png(out.path_join(s + ".png"))
