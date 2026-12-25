extends SceneTree
# The multiplayer results screen's view as one picture: <out.png>. Its camera stands still and only turns a little, so
# the picture is taken wider than that camera ever looks (tools/pack_table.py, OUTRO) and turned with it on the 3DS.
# Without the airplane, which flies there.
const TURN := Vector3(0.5434, -2.1732, 0.0)
const HIGH := 0.42     # half its height over its distance
var n := 0
var r : Node
func _init():
	r = load("res://multiplayer/scenes/mp_main.tscn").instantiate()
	_strip(r)
	get_root().add_child(r)
func _strip(k : Node) -> void:
	if k.get_script(): k.set_script(null)
	if k is AnimationPlayer: k.autoplay = ""
	for c in k.get_children(): _strip(c)
func _process(_d) -> bool:
	n += 1
	if n == 3:
		for u in ["main ui", "debugging"]: r.get_node(u).free()
		r.get_node("exterior environment main/exterior environment parent/airplane").visible = false
		var c : Camera3D = r.get_node("global camera")
		c.position = Vector3(-237.29, 29.4707, -205.443)
		c.rotation = TURN
		c.fov = rad_to_deg(2.0 * atan(HIGH))
		c.current = true
		var m : Node = r.get_node("light parent")   # MP_OutroManager.SetupOutroLight
		m.get_node("light_exterior moon").visible = false
		m.get_node("light_exterior sun").visible = true
		m.get_node("light_interior club upper light hit1").visible = false
		m.get_node("light_interior club upper light hit2").visible = false
		r.get_node("WorldEnvironment").environment = load("res://multiplayer/worldenvironments/mp_main_outro_environment.tres")
	if n < 90: return false
	get_root().get_texture().get_image().save_png(OS.get_cmdline_user_args()[0])
	return true
