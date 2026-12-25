extends SceneTree
# Reference renders of the original's multiplayer table (game v2.2.0), for A/B against the port's.
#   godot --path build/gproj220 --resolution 800x480 --script res://shot_mp.gd -- <out_dir> <shots.txt>
# mp_main.tscn with its scripts stripped, a user instance in each seat as MP_UserInstanceHandler places them, dressed
# as MP_UserCustomization does. shots.txt: name|seat|px,py,pz|rx,ry,rz|fov[|animator path@animation@time;...] a line
# (the camera in the seat's own space; the animations are played on every seat but the one looking, or, with "me:"
# before the path, on that one; position "own": its own camera, which those animations move).

const ROT := [0.0, -90.0, 180.0, 90.0]
const HEAD := ["gas mask", "respirator", "gas mask", "welding mask"]
const HAND_R := [1, 1, 1, 2]
const HAND_L := [1, 1, 2, 2]
var out_dir := ""
var shots := []
var seats := []
var cam : Camera3D
var idx := 0
var ids := false      # --ids: every mesh of the room in its own flat colour; prints which ones each camera sees
var id_paths := []
var seen := {}
var wait := 0

func _init():
	var args := OS.get_cmdline_user_args()
	if args[0] == "--ids":
		ids = true
		args = args.slice(1)
	out_dir = args[0]
	for l in FileAccess.get_file_as_string(args[1]).split("\n", false):
		if not l.begins_with("#"): shots.append(l.strip_edges().split("|"))
	var root : Node = load("res://multiplayer/scenes/mp_main.tscn").instantiate()
	_strip(root)
	for n in ["main ui", "debugging"]: root.get_node(n).free()
	get_root().add_child(root)
	var ps : PackedScene = load("res://multiplayer/instances/user_instance_main_1.tscn")
	for s in 4:
		var u : Node3D = ps.instantiate()
		_hands(u, s)
		_strip(u)
		for n in ["user ui", "debugging", "tabletop blockout", "user third person view2", "user third person view3", "user third person view4"]:
			if u.has_node(n): u.get_node(n).free()
		for n in ["hover pan object", "hover pan object_self", "user inspect object", "grid colliders parent"]: u.get_node(n).visible = false
		root.add_child(u)
		u.rotation_degrees = Vector3(0, ROT[s], 0)
		var look = u.get_node("user third person view/user model upper parent/user model kickback parent/user model main parent/user model secondary parent/user model look parent/placeholder visual model")
		for c in look.get_children(): c.visible = c.name == HEAD[s]
		seats.append(u)
	if ids:
		root.get_node("WorldEnvironment").free()
		for u in seats: u.visible = false
		_paint(root, root)
	cam = Camera3D.new()
	root.add_child(cam)

func _hands(n : Node, s : int) -> void:
	if n.name == "main hand instance":
		var r : bool = n.get("is_R") == true if n.get("is_R") != null else n.get_parent().name.contains("_R") or n.get_parent().name.contains(" R")
		var side := "R" if r else "L"
		n.get_child(0).visible = r
		n.get_child(1).visible = not r
		var sk : Node = n.get_child(0 if r else 1).get_child(0).get_child(0).get_child(0)
		var id : int = (HAND_R if r else HAND_L)[s]
		for c in sk.get_children(): c.visible = c.name.ends_with("default skin" if id == 1 else "wire hole")
		var p : AnimationPlayer = n.get_child(0 if r else 1).get_child(1)
		var track := _track(n)
		p.play("track_R_grabbing shotgun" if track == "track_R_shotgun trigger" else "track_%s_reset position" % side)
		p.advance(0)
		p.play(track)
		p.advance(0)
		p.set_meta("keep", true)
	for c in n.get_children(): _hands(c, s)

# the pose each hand instance is set to (its default_track; the script does not load here)
func _track(n : Node) -> String:
	var p := String(n.get_parent().name)
	for k in [["parent_R_default", "track_R_resting position"], ["parent_R_grabbing table", "track_R_holding table"],
			["parent_R_grabbing generic_cylinder", "track_R_item grab generic main_beer"], ["parent_R_grabbing generic_pinch", "track_R_item grab pinch_1"],
			["parent_R_grabbing generic", "track_R_item grab generic main"], ["parent R_point", "track_R_point"],
			["parent_L_default", "track_L_resting position"], ["parent_L_grabbing table", "track_L_holding table"],
			["parent_L_grabbing generic_cylinder", "track_L_item grab generic main_beer"], ["parent_L_grabbing generic", "track_L_item grab generic main"],
			["hand L_shotgun holding", "track_L_holding shotgun"], ["hand R_shotgun holding", "track_R_shotgun trigger"],
			["hand R_shotgun_grabbing", "track_R_grabbing shotgun"], ["hand L_holding briefcase", "track_L_holding briefcase"],
			["hand R_holding briefcase", "track_R_holding item briefcase"]]:
		if p.ends_with(k[0]): return k[1]
	print("no pose for ", n.get_path())
	return ""

func _strip(n : Node) -> void:
	if n.get_script(): n.set_script(null)
	if n is AnimationPlayer: n.autoplay = ""
	if n is AudioStreamPlayer or n is AudioStreamPlayer2D or n is AudioStreamPlayer3D: n.autoplay = false
	for c in n.get_children(): _strip(c)

func _paint(n : Node, root : Node) -> void:
	if n is MeshInstance3D and n.mesh and n.is_visible_in_tree():
		var i := id_paths.size() + 1
		id_paths.append(String(root.get_path_to(n)))
		var m := StandardMaterial3D.new()
		m.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
		m.albedo_color = Color8(((i >> 6) & 7) * 32 + 16, ((i >> 3) & 7) * 32 + 16, (i & 7) * 32 + 16)
		var old = n.get_active_material(0)
		if old is StandardMaterial3D and old.cull_mode != 0: m.cull_mode = old.cull_mode
		if old is StandardMaterial3D and old.transparency != 0:   # seen through: it may not hide what is behind it
			print("clear ", id_paths[-1])
			n.visible = false
		n.material_override = m
	for c in n.get_children(): _paint(c, root)

func _count(img : Image) -> void:
	for y in range(0, img.get_height(), 2):
		for x in range(0, img.get_width(), 2):
			var c := img.get_pixel(x, y)
			if c.r8 < 8 or c.g8 < 8 or c.b8 < 8: continue
			var i := ((c.r8 >> 5) << 6) | ((c.g8 >> 5) << 3) | (c.b8 >> 5)
			seen[i] = seen.get(i, 0) + 1

func _vec(s : String) -> Vector3:
	var p := s.split(",")
	return Vector3(float(p[0]), float(p[1]), float(p[2]))

func _process(_dt) -> bool:
	if idx >= shots.size():
		for i in seen:
			if i >= 1 and i <= id_paths.size(): print("seen ", seen[i], " ", id_paths[i - 1])
		return true
	var s = shots[idx]
	if wait == 0:
		var seat := int(s[1])
		for i in 4:
			var me := i == seat
			seats[i].get_node("user third person view").visible = not me
			if s.size() > 5:
				for a in s[5].split(";", false):
					if a.begins_with("me:") != me: continue
					a = a.trim_prefix("me:")
					var q = a.split("@")
					var p : AnimationPlayer = seats[i].get_node(q[0])
					if me and p.has_animation("RESET"):   # nothing left over from the shot before
						p.play("RESET")
						p.seek(0, true)
					p.play(q[1])
					p.seek(float(q[2]), true)
					p.pause()
		var b := Basis.IDENTITY
		if s[2] == "own":
			var own : Camera3D = seats[seat].find_children("*", "Camera3D", true, false)[0]
			own.current = true
			wait += 1
			return false
		b = Basis.from_euler(_vec(s[3]) * PI / 180.0)
		cam.global_transform = seats[seat].global_transform * Transform3D(b, _vec(s[2]))
		cam.fov = float(s[4])
		cam.current = true
	wait += 1
	if ids and wait == 3:
		_count(get_root().get_texture().get_image())
		idx += 1
		wait = 0
	elif wait == 12:
		get_root().get_texture().get_image().save_png(out_dir.path_join(s[0] + ".png"))
		print("saved ", s[0])
		idx += 1
		wait = 0
	return false
