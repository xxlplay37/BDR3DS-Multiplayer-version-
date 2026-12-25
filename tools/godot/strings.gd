# Exports the game's own UI/dialogue strings for one locale to a text file (key|text per line), read by
# the 3DS build from romfs/data/text_<LOCALE>.txt. Keys are the tr("...") keys used in res://scripts.
# Usage: godot --headless --path <project> --script res://strings.gd -- <out file> [LOCALE] [table [folder of the readable project]]
# "table": the multiplayer's texts instead (tr() keys and scene strings under res://multiplayer), for romfs/table.
extends SceneTree

func _init():
	var args = OS.get_cmdline_user_args()
	var out_path = args[0]
	var locale = args[1] if args.size() > 1 else "EN"
	TranslationServer.set_locale(locale)
	var keys = {}
	if args.size() > 2 and args[2] == "table":
		_table(out_path, locale, args[3] if args.size() > 3 else "res:/")
		return
	var re = RegEx.new()
	re.compile("tr\\(\"([^\"]+)\"\\)")
	var dir = DirAccess.open("res://scripts")
	for f in dir.get_files():
		if not f.ends_with(".gd"):
			continue
		var text = FileAccess.get_file_as_string("res://scripts/" + f)
		for m in re.search_all(text):
			keys[m.get_string(1)] = true
	# keys referenced from scene exports (dialogue arrays etc.) are UPPER_CASE strings in .tscn files
	var re2 = RegEx.new()
	re2.compile("\"([A-Z][A-Z0-9_ ]{2,})\"")
	var scenes = ["res://scenes/main.tscn", "res://scenes/menu.tscn", "res://scenes/death.tscn", "res://scenes/heaven.tscn"]
	# item names and descriptions live in the item instance scenes
	for f2 in DirAccess.open("res://instances").get_files():
		if f2.ends_with(".tscn"): scenes.append("res://instances/" + f2)
	# and in the scripts, for keys passed to tr() through a variable (DonUnlockManager's "DOUBLE UNLOCK")
	for f3 in dir.get_files():
		if f3.ends_with(".gd"): scenes.append("res://scripts/" + f3)
	for scene in scenes:
		var t = FileAccess.get_file_as_string(scene)
		for m in re2.search_all(t):
			keys[m.get_string(1)] = true
	var f = FileAccess.open(out_path, FileAccess.WRITE)
	var n = 0
	for k in keys.keys():
		var v = TranslationServer.translate(k)
		if v != k:
			f.store_line(k + "|" + String(v).replace("\n", "\\n"))
			n += 1
	f.close()
	print("strings: ", n, " for ", locale)
	quit()

# root: a copy of the project with readable scripts (the packaged one holds them compiled)
func _table(out_path, locale, root):
	var tr_ : Translation = load("res://multiplayer/mp_localization/Buckshot Roulette - Localization Sheet - multiplayer24.%s.translation" % locale)
	var base : Translation = null
	for d in ["res://localization"]:
		if DirAccess.dir_exists_absolute(d):
			for n in DirAccess.get_files_at(d):
				if n.ends_with("." + locale + ".translation"): base = load(d + "/" + n)
	var re = RegEx.new()
	re.compile("\"([A-Z][A-Z0-9_ ]{2,})\"")
	var keys = {}
	var todo = [root + "/multiplayer"]
	while todo.size():
		var d = todo.pop_back()
		for s in DirAccess.get_directories_at(d): todo.append(d + "/" + s)
		for n in DirAccess.get_files_at(d):
			if n.ends_with(".gd") or n.ends_with(".tscn") or n.ends_with(".tres"):
				for m in re.search_all(FileAccess.get_file_as_string(d + "/" + n)): keys[m.get_string(1)] = true
	var f = FileAccess.open(out_path, FileAccess.WRITE)
	var got = 0
	for k in keys.keys():
		var v = String(tr_.get_message(k))
		if v == "" and base: v = String(base.get_message(k))
		if v == "": v = String(TranslationServer.translate(k))
		if v != "" and v != k:
			f.store_line(k + "|" + v.replace("\n", "\\n"))
			got += 1
	f.close()
	print("strings: ", got, " for ", locale)
	quit()
