extends SceneTree
# Reference renders from the original renderer, for A/B against the 3DS port.
#   godot --path build/gproj --resolution 800x480 --script res://shot.gd -- <out_dir> [socket names...]
# Loads main.tscn with scripts stripped and autoplay off (the same static state the port loads),
# moves the Camera to each CameraManager socket, and saves <out_dir>/<socket>.png.

var out_dir := ""
var sockets := []
var want := []
var cam : Camera3D
var idx := 0
var wait := 0

func _init():
	var args := OS.get_cmdline_user_args()
	out_dir = args[0]
	want = args.slice(1)
	if want.size() > 0 and want[0] == "--lighting":
		want = want.slice(1)
		get_root().debug_draw = Viewport.DEBUG_DRAW_LIGHTING
	var dialogue_text := ""
	if want.size() > 1 and want[0] == "--dialogue":
		dialogue_text = want[1]
		want = want.slice(2)
	var counter := false
	if want.size() > 0 and want[0] == "--counter":
		want = want.slice(1)
		counter = true
	var root : Node = load("res://scenes/main.tscn").instantiate()
	_collect(root)
	_strip(root)
	get_root().add_child(root)
	print("adapter ", RenderingServer.get_video_adapter_name(), " ", RenderingServer.get_rendering_device() != null)
	cam = root.get_node("Camera")
	if counter:
		# the health counter as the game shows it after boot (2 charges each, player label stand-in)
		var ui := "tabletop parent/main tabletop/health counter/health counter ui parent/"
		for p in ["health UI_dealer side", "health UI_player side", "health UI_dividing line"]:
			root.get_node(ui + p).visible = true
		root.get_node(ui + "health UI_player side/text_player").text = "PLAYER"
		for side in [["health UI_player side/symbol_player", "health UI_player side/symbol_player blank"], ["health UI_dealer side/symbol_dealer", "health UI_dealer side/symbol_dealer blank"]]:
			root.get_node(ui + side[1]).visible = true
			for i in range(1, 7):
				root.get_node(ui + side[0] + str(i)).visible = i <= 2
	var vb = root.get_node_or_null("Camera/dialogue UI/viewblocker parent/viewblcoker")
	print("viewblocker ", vb, " ", vb.visible if vb else "-", " ", vb.is_visible_in_tree() if vb else "-")
	if vb: vb.visible = false
	cam.current = true
	if dialogue_text != "":
		# the dialogue box as DialogueManager shows it (backdrop + label), fully typed
		var md = root.get_node("Camera/dialogue UI/main dialogue")
		md.visible = true
		var bd = root.get_node("Camera/dialogue UI/main dialogue/dialogue backdrop")
		var lb = root.get_node("Camera/dialogue UI/main dialogue/dialogue text")
		bd.visible = true
		lb.visible = true
		lb.text = dialogue_text.replace("\\n", "\n")
		lb.visible_characters = -1
		var idesc = root.get_node_or_null("Camera/dialogue UI/item description")
		if idesc: idesc.visible = false
		print("dialogue: md ", md.is_visible_in_tree(), " bd ", bd.is_visible_in_tree(), " lb ", lb.is_visible_in_tree(), " text ", lb.text)
	if want.is_empty():
		for s in sockets: want.append(s.socketName)

func _collect(n : Node) -> void:
	var sc = n.get_script()
	if sc and sc.resource_path.ends_with("CameraManager.gd"):
		sockets = n.socketArray
	for c in n.get_children(): _collect(c)

func _strip(n : Node) -> void:
	if n.get_script(): n.set_script(null)
	if n is AnimationPlayer: n.autoplay = ""
	# 2D UI starts in states the game's scripts set up; keep only the post-processing layer
	if n.name == "dialogue UI" or n.name == "blood splatter plane":
		n.visible = false
		_hide_all(n)
	for c in n.get_children(): _strip(c)

func _socket(name : String):
	for s in sockets:
		if s.socketName == name: return s
	return null

func _process(_dt) -> bool:
	if idx >= want.size(): return true
	if wait == 0:
		var s = _socket(want[idx])
		if s == null:
			print("no socket ", want[idx]); idx += 1; return false
		cam.position = s.pos
		cam.rotation_degrees = s.rot
		cam.fov = s.fov
	wait += 1
	if wait == 12:
		print("cam ", cam.global_transform, " fov ", cam.fov, " keep ", cam.keep_aspect, " hoff ", cam.h_offset, " voff ", cam.v_offset, " size ", get_root().size)
		var img := get_root().get_texture().get_image()
		var path : String = out_dir.path_join(String(want[idx]).replace(" ", "_") + ".png")
		img.save_png(path)
		print("saved ", path)
		idx += 1
		wait = 0
	return false

func _hide_all(n : Node) -> void:
	if n is CanvasItem: n.visible = false
	for c in n.get_children(): _hide_all(c)
