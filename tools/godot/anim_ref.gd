extends SceneTree
# What Godot's own AnimationPlayer sets, for checking the engine's (tests/host/test_anim.cpp).
#   godot --headless --path <proj> --script res://anim_ref.gd -- <out.txt> <scene.tscn> [skip,skip...]
# A line per animated property and moment: player \t animation \t time \t node \t property \t values...

var out : FileAccess
var top : Node
var skip := []

func _init():
	var args := OS.get_cmdline_user_args()
	out = FileAccess.open(args[0], FileAccess.WRITE)
	if args.size() > 2: skip = args[2].split(",")
	top = load(args[1]).instantiate()
	_strip(top)
	get_root().add_child(top)
	_walk(top)
	out.close()
	quit()

func _strip(n : Node) -> void:
	if n.get_script(): n.set_script(null)
	if n is AnimationPlayer: n.autoplay = ""
	for c in n.get_children(): _strip(c)

func _walk(n : Node) -> void:
	var path := String(top.get_path_to(n))
	for s in skip: if path.contains(s): return
	if n is AnimationPlayer: _player(n, path)
	for c in n.get_children(): _walk(c)

func _player(p : AnimationPlayer, path : String) -> void:
	var base := p.get_node(p.root_node)
	for an in p.get_animation_list():
		if an == "RESET": continue
		var a := p.get_animation(an)
		for step in 9:
			var t : float = a.length * [0.0, 0.07, 0.19, 0.31, 0.46, 0.58, 0.73, 0.91, 1.0][step]
			for i in a.get_track_count():
				if a.track_get_type(i) != Animation.TYPE_VALUE or a.track_get_key_count(i) == 0: continue
				if a.value_track_get_update_mode(i) == Animation.UPDATE_DISCRETE: continue
				var np := a.track_get_path(i)
				var target := base.get_node_or_null(NodePath(np.get_concatenated_names()))
				var prop := String(np.get_concatenated_subnames())
				if target == null or not prop in ["position", "rotation", "scale", "fov", "light_energy"]: continue
				var twice := false   # a second track drives one of its axes as well
				for j in a.get_track_count():
					if j != i and String(a.track_get_path(j)).begins_with(String(np) + ":"): twice = true
				if twice: continue
				var v = a.value_track_interpolate(i, t)
				var s := ("%f %f %f" % [v.x, v.y, v.z]) if v is Vector3 else "%f" % v
				out.store_line("\t".join([path, an, "%f" % t, String(top.get_path_to(target)), prop, s]))
