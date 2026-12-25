# Headless Godot 4.1 exporter for BR3DS.
# Run from a COPY of the user's project (never the original):
#   godot --headless --path build/gproj --script res://dump.gd -- <out_dir> <scene.tscn> [...]
# Writes, per scene, <out_dir>/<name>.json (node tree, resources, animations, UI layout,
# script exported values) and <out_dir>/<name>.bin (vertex/index data referenced by offset).
extends SceneTree

var out_dir := ""
var bin : FileAccess
var res_ids := {}          # instance id -> [kind, index]
var R := {"mesh": [], "material": [], "texture": [], "audio": [], "font": [], "skin": [], "res": [], "other": []}
var scene_root : Node
var tex_dir := ""

func _init():
	var args := OS.get_cmdline_user_args()
	out_dir = args[0]
	TranslationServer.set_locale("EN")
	tex_dir = out_dir.path_join("embedded")
	DirAccess.make_dir_recursive_absolute(tex_dir)
	_run.call_deferred(args.slice(1))

func _run(scenes):
	for s in scenes:
		await _dump_scene(s)
	quit()

func _dump_scene(path : String) -> void:
	res_ids.clear()
	for k in R: R[k] = []
	var name := path.get_file().get_basename()
	print("dumping ", path)
	var ps : PackedScene = load(path)
	scene_root = ps.instantiate()
	bin = FileAccess.open(out_dir.path_join(name + ".bin"), FileAccess.WRITE)
	# Record script variables BEFORE stripping scripts (they hold the game's tuning data).
	var scriptvars := {}
	_collect_script_vars(scene_root, scriptvars)
	_strip_scripts(scene_root)
	root.add_child(scene_root)
	# Let Controls lay out against the 960x540 project viewport.
	await process_frame
	await process_frame
	var nodes := []
	_walk(scene_root, -1, nodes)
	var out := {
		"scene": path, "viewport": [960, 540],
		"nodes": nodes, "script_vars": scriptvars,
		"resources": R,
	}
	bin.close()
	var f := FileAccess.open(out_dir.path_join(name + ".json"), FileAccess.WRITE)
	f.store_string(JSON.stringify(out, "", false))
	f.close()
	root.remove_child(scene_root)
	scene_root.free()

# ---------------------------------------------------------------- scripts
func _collect_script_vars(n : Node, acc : Dictionary) -> void:
	var sc = n.get_script()
	if sc:
		var d := {"_script": sc.resource_path}
		for p in n.get_property_list():
			if p.usage & PROPERTY_USAGE_SCRIPT_VARIABLE:
				d[p.name] = jv(n.get(p.name))
		acc[str(scene_root.get_path_to(n))] = d
	for c in n.get_children():
		_collect_script_vars(c, acc)

func _strip_scripts(n : Node) -> void:
	if n.get_script(): n.set_script(null)
	for c in n.get_children(): _strip_scripts(c)

# ---------------------------------------------------------------- nodes
func _walk(n : Node, parent : int, nodes : Array) -> void:
	var d := {"name": str(n.name), "type": n.get_class(), "parent": parent,
		"path": str(scene_root.get_path_to(n))}
	var idx := nodes.size()
	nodes.append(d)
	if n is Node3D:
		d["xf"] = jv(n.transform)
		d["visible"] = n.visible
		d["top_level"] = n.top_level
	if n is VisualInstance3D:
		d["layers"] = n.layers
	if n is GeometryInstance3D:
		d["cast_shadow"] = n.cast_shadow
		d["transparency"] = n.transparency
		if n.material_override: d["material_override"] = ref(n.material_override)
	if n is MeshInstance3D:
		if n.mesh:
			d["mesh"] = ref(n.mesh)
			var ov := []
			for i in n.mesh.get_surface_count():
				var m = n.get_surface_override_material(i)
				ov.append(ref(m) if m else null)
			d["surface_override"] = ov
		if n.skin: d["skin"] = ref(n.skin)
		d["skeleton"] = str(n.skeleton)
	if n is Skeleton3D:
		var bones := []
		for b in n.get_bone_count():
			bones.append({"name": n.get_bone_name(b), "parent": n.get_bone_parent(b),
				"rest": jv(n.get_bone_rest(b)),
				"pos": jv(n.get_bone_pose_position(b)), "rot": jv(n.get_bone_pose_rotation(b)),
				"scl": jv(n.get_bone_pose_scale(b))})
		d["bones"] = bones
	if n is BoneAttachment3D:
		d["bone_name"] = n.bone_name
		d["bone_idx"] = n.bone_idx
	if n is Light3D:
		d["light"] = {"color": jv(n.light_color), "energy": n.light_energy,
			"indirect": n.light_indirect_energy, "negative": n.light_negative,
			"shadow": n.shadow_enabled, "bake": n.light_bake_mode,
			"cull_mask": n.light_cull_mask}
		if n is OmniLight3D:
			d["light"]["range"] = n.omni_range
			d["light"]["atten"] = n.omni_attenuation
		if n is SpotLight3D:
			d["light"]["range"] = n.spot_range
			d["light"]["atten"] = n.spot_attenuation
			d["light"]["angle"] = n.spot_angle
			d["light"]["angle_atten"] = n.spot_angle_attenuation
		if n is DirectionalLight3D:
			d["light"]["directional"] = true
	if n is Camera3D:
		d["camera"] = {"fov": n.fov, "near": n.near, "far": n.far, "current": n.current,
			"keep_aspect": n.keep_aspect, "projection": n.projection, "size": n.size,
			"cull_mask": n.cull_mask}
	if n is Label3D:
		d["label3d"] = {"text": n.text, "font": ref(n.font) if n.font else null,
			"font_size": n.font_size, "pixel_size": n.pixel_size, "modulate": jv(n.modulate),
			"outline_modulate": jv(n.outline_modulate), "outline_size": n.outline_size,
			"h_align": n.horizontal_alignment, "v_align": n.vertical_alignment,
			"billboard": n.billboard, "no_depth_test": n.no_depth_test, "shaded": n.shaded,
			"double_sided": n.double_sided, "width": n.width, "autowrap": n.autowrap_mode,
			"line_spacing": n.line_spacing, "uppercase": n.uppercase, "offset": jv(n.offset),
			"alpha_cut": n.alpha_cut, "render_priority": n.render_priority,
			"outline_render_priority": n.outline_render_priority}
	if n is GPUParticles3D:
		var pm = n.process_material
		d["particles"] = {"amount": n.amount, "lifetime": n.lifetime, "emitting": n.emitting,
			"one_shot": n.one_shot, "explosiveness": n.explosiveness, "randomness": n.randomness,
			"speed_scale": n.speed_scale, "local_coords": n.local_coords,
			"draw_pass": ref(n.draw_pass_1) if n.draw_pass_1 else null,
			"process": res_props(pm) if pm else null}
	if n is AudioStreamPlayer or n is AudioStreamPlayer2D or n is AudioStreamPlayer3D:
		d["audio"] = {"stream": ref(n.stream) if n.stream else null, "volume_db": n.volume_db,
			"pitch": n.pitch_scale, "bus": str(n.bus), "autoplay": n.autoplay}
		if n is AudioStreamPlayer3D:
			d["audio"]["unit_size"] = n.unit_size
			d["audio"]["max_db"] = n.max_db
			d["audio"]["max_distance"] = n.max_distance
	if n is CollisionShape3D and n.shape:
		d["shape"] = res_props(n.shape)
		d["shape"]["_class"] = n.shape.get_class()
		d["disabled"] = n.disabled
	if n is CollisionObject3D:
		d["collision_layer"] = n.collision_layer
	if n is WorldEnvironment and n.environment:
		d["environment"] = res_props(n.environment)
	if n is CanvasItem:
		d["visible"] = n.visible
		d["modulate"] = jv(n.modulate)
		d["self_modulate"] = jv(n.self_modulate)
		d["z_index"] = n.z_index
		if n.material: d["material"] = ref(n.material)
	if n is CanvasLayer:
		d["layer"] = n.layer
		d["visible"] = n.visible
	if n is Control:
		d["rect"] = jv(n.get_global_rect())
		d["rotation"] = n.rotation
		d["scale"] = jv(n.scale)
		d["pivot"] = jv(n.pivot_offset)
		d["clip"] = n.clip_contents
		var font = n.get_theme_font("font")
		d["theme"] = {"font": ref(font) if font else null,
			"font_size": n.get_theme_font_size("font_size"),
			"font_color": jv(n.get_theme_color("font_color")),
			"outline_size": n.get_theme_constant("outline_size"),
			"font_outline_color": jv(n.get_theme_color("font_outline_color")),
			"line_spacing": n.get_theme_constant("line_spacing")}
	if n is Label:
		d["label"] = {"text": n.text, "tr": tr(n.text), "h_align": n.horizontal_alignment, "v_align": n.vertical_alignment,
			"autowrap": n.autowrap_mode, "uppercase": n.uppercase, "visible_ratio": n.visible_ratio,
			"visible_characters": n.visible_characters}
		if n.label_settings: d["label"]["settings"] = res_props(n.label_settings)
	if n is Button:
		d["button"] = {"text": n.text, "flat": n.flat, "disabled": n.disabled,
			"icon": ref(n.icon) if n.icon else null}
	if n is TextureRect:
		d["texrect"] = {"texture": ref(n.texture) if n.texture else null,
			"stretch": n.stretch_mode, "expand": n.expand_mode, "flip_h": n.flip_h, "flip_v": n.flip_v}
	if n is ColorRect:
		d["color"] = jv(n.color)
	if n is Panel:
		pass
	if n is AnimationPlayer:
		d["anim"] = _dump_player(n)
	var kids := []
	for c in n.get_children():
		kids.append(nodes.size())
		_walk(c, idx, nodes)
	d["children"] = kids

# ---------------------------------------------------------------- animation
func _dump_player(ap : AnimationPlayer) -> Dictionary:
	var base : Node = ap.get_node_or_null(ap.root_node)
	var anims := {}
	for lib_name in ap.get_animation_library_list():
		var lib := ap.get_animation_library(lib_name)
		for an in lib.get_animation_list():
			var a : Animation = lib.get_animation(an)
			var key = an if lib_name == "" else str(lib_name) + "/" + str(an)
			anims[key] = _dump_anim(a, base)
	return {"root": str(ap.root_node), "autoplay": ap.autoplay, "speed": ap.speed_scale,
		"current": ap.assigned_animation, "playback_default_blend": ap.playback_default_blend_time,
		"animations": anims}

func _dump_anim(a : Animation, base : Node) -> Dictionary:
	var tracks := []
	for t in a.get_track_count():
		var np : NodePath = a.track_get_path(t)
		var node_part := NodePath(str(np).get_slice(":", 0)) if str(np).contains(":") else np
		var target = base.get_node_or_null(node_part) if base else null
		var tr := {"type": a.track_get_type(t), "path": str(np),
			"target": str(scene_root.get_path_to(target)) if target else null,
			"target_type": target.get_class() if target else null,
			"sub": str(np).substr(str(np).find(":") + 1) if str(np).contains(":") else "",
			"interp": a.track_get_interpolation_type(t), "enabled": a.track_is_enabled(t),
			"loop_wrap": a.track_get_interpolation_loop_wrap(t)}
		if a.track_get_type(t) == Animation.TYPE_VALUE:
			tr["update"] = a.value_track_get_update_mode(t)
		var keys := []
		for k in a.track_get_key_count(t):
			var key := {"t": a.track_get_key_time(t, k), "tr": a.track_get_key_transition(t, k)}
			match a.track_get_type(t):
				Animation.TYPE_METHOD:
					key["method"] = str(a.method_track_get_name(t, k))
					key["args"] = jv(a.method_track_get_params(t, k))
				Animation.TYPE_AUDIO:
					var st = a.audio_track_get_key_stream(t, k)
					key["stream"] = ref(st) if st else null
					key["start"] = a.audio_track_get_key_start_offset(t, k)
					key["end"] = a.audio_track_get_key_end_offset(t, k)
				Animation.TYPE_BEZIER:
					key["v"] = a.bezier_track_get_key_value(t, k)
					key["in"] = jv(a.bezier_track_get_key_in_handle(t, k))
					key["out"] = jv(a.bezier_track_get_key_out_handle(t, k))
				Animation.TYPE_ANIMATION:
					key["anim"] = str(a.animation_track_get_key_animation(t, k))
				_:
					key["v"] = jv(a.track_get_key_value(t, k))
			keys.append(key)
		tr["keys"] = keys
		tracks.append(tr)
	return {"length": a.length, "loop": a.loop_mode, "step": a.step, "tracks": tracks}

# ---------------------------------------------------------------- resources
func ref(r):
	if r == null: return null
	var id = r.get_instance_id()
	if res_ids.has(id): return res_ids[id]
	var kind := "other"
	if r is Mesh: kind = "mesh"
	elif r is Material: kind = "material"
	elif r is Texture: kind = "texture"
	elif r is AudioStream: kind = "audio"
	elif r is Font: kind = "font"
	elif r is Skin: kind = "skin"
	elif r is Resource and r.get_script(): kind = "res"
	var h := [kind, R[kind].size()]
	res_ids[id] = h
	R[kind].append(null)   # reserve slot (handles cycles)
	var d := {"class": r.get_class(), "path": r.resource_path, "name": r.resource_name}
	match kind:
		"mesh": _mesh(r, d)
		"material": _material(r, d)
		"texture": _texture(r, d)
		"audio": _audio(r, d)
		"font": _font(r, d)
		"skin": _skin(r, d)
		_:
			if r is PackedScene: pass   # referenced by path; dumped as its own scene
			else: d.merge(res_props(r))
	R[kind][h[1]] = d
	return h

func _bin(bytes : PackedByteArray) -> Array:
	# 16-byte aligned blobs
	var pos := bin.get_position()
	bin.store_buffer(bytes)
	var pad := (16 - bytes.size() % 16) % 16
	for i in pad: bin.store_8(0)
	return [pos, bytes.size()]

func _mesh(m : Mesh, d : Dictionary) -> void:
	var surfs := []
	d["aabb"] = jv(m.get_aabb())
	for i in m.get_surface_count():
		var arr := m.surface_get_arrays(i)
		var s := {"material": ref(m.surface_get_material(i)) if m.surface_get_material(i) else null,
			"primitive": m.surface_get_primitive_type(i) if m is ArrayMesh else Mesh.PRIMITIVE_TRIANGLES}
		var v : PackedVector3Array = arr[Mesh.ARRAY_VERTEX]
		s["count"] = v.size()
		s["vertex"] = _bin(v.to_byte_array())
		if arr[Mesh.ARRAY_NORMAL] != null: s["normal"] = _bin(arr[Mesh.ARRAY_NORMAL].to_byte_array())
		if arr[Mesh.ARRAY_TEX_UV] != null: s["uv"] = _bin(arr[Mesh.ARRAY_TEX_UV].to_byte_array())
		if arr[Mesh.ARRAY_TEX_UV2] != null: s["uv2"] = _bin(arr[Mesh.ARRAY_TEX_UV2].to_byte_array())
		if arr[Mesh.ARRAY_COLOR] != null: s["color"] = _bin(arr[Mesh.ARRAY_COLOR].to_byte_array())
		if arr[Mesh.ARRAY_BONES] != null:
			var b = arr[Mesh.ARRAY_BONES]
			s["bones"] = _bin(PackedInt32Array(b).to_byte_array())
			s["bones_per_vertex"] = PackedInt32Array(b).size() / max(1, v.size())
		if arr[Mesh.ARRAY_WEIGHTS] != null: s["weights"] = _bin(PackedFloat32Array(arr[Mesh.ARRAY_WEIGHTS]).to_byte_array())
		if arr[Mesh.ARRAY_INDEX] != null:
			s["index"] = _bin(PackedInt32Array(arr[Mesh.ARRAY_INDEX]).to_byte_array())
			s["index_count"] = arr[Mesh.ARRAY_INDEX].size()
		surfs.append(s)
	d["surfaces"] = surfs
	d["props"] = res_props(m)

func _material(m : Material, d : Dictionary) -> void:
	d["render_priority"] = m.render_priority
	if m.next_pass: d["next_pass"] = ref(m.next_pass)
	if m is BaseMaterial3D:
		var keys := ["albedo_color", "transparency", "shading_mode", "cull_mode", "no_depth_test",
			"blend_mode", "depth_draw_mode", "alpha_scissor_threshold", "alpha_antialiasing_mode",
			"uv1_scale", "uv1_offset", "uv1_triplanar", "texture_filter", "texture_repeat",
			"vertex_color_use_as_albedo", "vertex_color_is_srgb", "billboard_mode",
			"emission_enabled", "emission", "emission_energy_multiplier", "emission_operator",
			"metallic", "roughness", "specular_mode", "diffuse_mode", "disable_ambient_light",
			"disable_receive_shadows", "fixed_size", "grow", "grow_amount", "proximity_fade_enabled",
			"distance_fade_mode", "shadow_to_opacity", "use_point_size", "point_size", "rim_enabled",
			"backlight_enabled", "heightmap_enabled", "normal_enabled", "detail_enabled", "refraction_enabled"]
		for k in keys: d[k] = jv(m.get(k))
		for t in ["albedo_texture", "emission_texture", "normal_texture", "detail_albedo", "roughness_texture"]:
			var tx = m.get(t)
			d[t] = ref(tx) if tx else null
	elif m is ShaderMaterial:
		var sh : Shader = m.shader
		d["shader"] = sh.resource_path if sh else null
		d["shader_code"] = sh.code if sh and (sh.resource_path == "" or sh.resource_path.contains("::")) else null
		var params := {}
		if sh:
			for u in sh.get_shader_uniform_list():
				var v = m.get_shader_parameter(u.name)
				params[u.name] = ref(v) if v is Resource else jv(v)
		d["params"] = params
	else:
		d.merge(res_props(m))

var _emb := 0
func _texture(t : Texture, d : Dictionary) -> void:
	d["w"] = t.get_width()
	d["h"] = t.get_height()
	var p : String = t.resource_path
	var file_ok := p != "" and not p.contains("::") and FileAccess.file_exists(p)
	if t is CompressedTexture2D:
		d["load_path"] = t.load_path
	if t is AtlasTexture:
		d["atlas"] = ref(t.atlas)
		d["region"] = jv(t.region)
		d["margin"] = jv(t.margin)
	elif t is GradientTexture1D or t is GradientTexture2D or t is NoiseTexture2D or t is ImageTexture or not file_ok:
		var img : Image = null
		if t is Texture2D: img = t.get_image()
		if img:
			if img.is_compressed(): img.decompress()
			var fn := "emb_%d_%s.png" % [_emb, str(t.get_instance_id())]
			_emb += 1
			img.save_png(tex_dir.path_join(fn))
			d["embedded_png"] = fn
		d["props"] = res_props(t)

func _audio(a : AudioStream, d : Dictionary) -> void:
	d["length"] = a.get_length()
	if a is AudioStreamOggVorbis or a is AudioStreamMP3:
		d["loop"] = a.loop
		d["loop_offset"] = a.loop_offset
	if a is AudioStreamWAV:
		d["loop_mode"] = a.loop_mode
	if a is AudioStreamRandomizer:
		var st := []
		for i in a.streams_count: st.append(ref(a.get_stream(i)))
		d["streams"] = st
		d["random_pitch"] = a.random_pitch
		d["random_volume_offset_db"] = a.random_volume_offset_db

func _font(f : Font, d : Dictionary) -> void:
	d.merge(res_props(f))
	if f is FontVariation and f.base_font: d["base"] = ref(f.base_font)
	var fb := []
	for x in f.fallbacks: fb.append(ref(x))
	d["fallbacks"] = fb

func _skin(s : Skin, d : Dictionary) -> void:
	var binds := []
	for i in s.get_bind_count():
		binds.append({"bone": s.get_bind_bone(i), "name": str(s.get_bind_name(i)), "pose": jv(s.get_bind_pose(i))})
	d["binds"] = binds

func res_props(r : Object) -> Dictionary:
	var d := {"_class": r.get_class()}
	if r is Resource:
		d["_path"] = r.resource_path
		if r.get_script(): d["_script"] = r.get_script().resource_path
	for p in r.get_property_list():
		if p.usage & PROPERTY_USAGE_STORAGE and not p.name.begins_with("resource_") and p.name != "script":
			var v = r.get(p.name)
			if v is PackedByteArray or v is PackedVector3Array and v.size() > 64:
				continue
			d[p.name] = jv(v)
	return d

# ---------------------------------------------------------------- variants
func jv(v):
	match typeof(v):
		TYPE_NIL, TYPE_BOOL, TYPE_INT, TYPE_STRING: return v
		TYPE_FLOAT: return v if is_finite(v) else 0.0
		TYPE_STRING_NAME: return str(v)
		TYPE_NODE_PATH: return {"_np": str(v)}
		TYPE_VECTOR2, TYPE_VECTOR2I: return [v.x, v.y]
		TYPE_VECTOR3, TYPE_VECTOR3I: return [v.x, v.y, v.z]
		TYPE_VECTOR4, TYPE_VECTOR4I: return [v.x, v.y, v.z, v.w]
		TYPE_QUATERNION: return [v.x, v.y, v.z, v.w]
		TYPE_COLOR: return [v.r, v.g, v.b, v.a]
		TYPE_RECT2, TYPE_RECT2I: return [v.position.x, v.position.y, v.size.x, v.size.y]
		TYPE_AABB: return [v.position.x, v.position.y, v.position.z, v.size.x, v.size.y, v.size.z]
		TYPE_BASIS: return [v.x.x, v.x.y, v.x.z, v.y.x, v.y.y, v.y.z, v.z.x, v.z.y, v.z.z]
		TYPE_TRANSFORM3D:
			var b : Basis = v.basis
			return [b.x.x, b.x.y, b.x.z, b.y.x, b.y.y, b.y.z, b.z.x, b.z.y, b.z.z, v.origin.x, v.origin.y, v.origin.z]
		TYPE_TRANSFORM2D: return [v.x.x, v.x.y, v.y.x, v.y.y, v.origin.x, v.origin.y]
		TYPE_ARRAY:
			var a := []
			for x in v: a.append(jv(x))
			return a
		TYPE_DICTIONARY:
			var o := {}
			for k in v: o[str(k)] = jv(v[k])
			return o
		TYPE_PACKED_STRING_ARRAY: return Array(v)
		TYPE_PACKED_INT32_ARRAY, TYPE_PACKED_INT64_ARRAY, TYPE_PACKED_FLOAT32_ARRAY, TYPE_PACKED_FLOAT64_ARRAY:
			return Array(v)
		TYPE_PACKED_VECTOR2_ARRAY, TYPE_PACKED_VECTOR3_ARRAY, TYPE_PACKED_COLOR_ARRAY:
			var a := []
			for x in v: a.append(jv(x))
			return a
		TYPE_OBJECT:
			if v == null: return null
			if v is Node:
				return {"_node": str(scene_root.get_path_to(v)) if scene_root.is_ancestor_of(v) or v == scene_root else str(v.name)}
			if v is Resource: return {"_ref": ref(v)}
			return {"_obj": v.get_class()}
		_:
			return str(v)
