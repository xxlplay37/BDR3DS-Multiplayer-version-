extends SceneTree
# The noise texture of the multiplayer lobby's tape effect (mp_lobby.tscn, "rect vhs grain"), as 512 x 512 bytes.
#   godot --headless --path <project> --script res://lobby_noise.gd -- <out.bin>
func _init():
	var l = load("res://multiplayer/scenes/mp_lobby.tscn").instantiate()
	var t = l.get_node("ui/vhs grain/rect vhs grain").material.get_shader_parameter("noise_texture")
	while t.get_image() == null: await process_frame
	var im : Image = t.get_image()
	im.clear_mipmaps()
	im.convert(Image.FORMAT_L8)
	FileAccess.open(OS.get_cmdline_user_args()[0], FileAccess.WRITE).store_buffer(im.get_data())
	quit()
