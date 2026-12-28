package underlying.rhythm;

import sys.FileSystem;
import tooling.fun.TextureSystem;

using StringTools;


@:publicFields
class NoteskinManager {
	static var MAX_CACHED_NOTESKINS:Int = 15;

	static var textureCache:Array<Texture> = null;

	static var currentLoadedNoteskins:FakeStringMap<NoteskinHandle> = new FakeStringMap<NoteskinHandle>();

	static function init() {
		if (textureCache != null || currentLoadedNoteskins.keys.length > 0) {
			disposeAll();
		}

		textureCache = [];

		var skinFolder = Paths.asset('assets/images/noteskins');
		var skinFolderFolders = FileSystem.readDirectory(skinFolder);

		var skinNames:Array<String> = [];
		for (dir in skinFolderFolders) {
			var subfolder = '$skinFolder/$dir';
			if (subfolder.endsWith(".png") || subfolder.endsWith(".xml") || subfolder.endsWith(".txt"))
				continue;
			if (!FileSystem.isDirectory(subfolder))
				continue;

			var folderFiles = FileSystem.readDirectory(subfolder);
			var hasDataJson = folderFiles.contains("data.json");
			var hasAnyPng = false;
			for (f in folderFiles) {
				if (f.endsWith(".png")) {
					hasAnyPng = true;
					break;
				}
			}
			if (hasDataJson || hasAnyPng) {
				skinNames.push(dir);
			}
		}

		var totalSkins = skinNames.length;
		if (totalSkins > MAX_CACHED_NOTESKINS) {
			trace('NoteskinManager.init: WARNING — $totalSkins skins found, cap is $MAX_CACHED_NOTESKINS. '
				+ 'First $MAX_CACHED_NOTESKINS get textures; ${totalSkins - MAX_CACHED_NOTESKINS} parked.');
		}

		for (i => skinName in skinNames) {
			var handle = new NoteskinHandle(skinName);
			if (i < MAX_CACHED_NOTESKINS) {
				handle.loadTexture();
				if (!handle.loaded) {
					trace('NoteskinManager.init: skin "$skinName" failed to load — handle exists but has no texture');
				}
			} else {
				trace('NoteskinManager.init: parked "$skinName" (over $MAX_CACHED_NOTESKINS cap)');
			}
			currentLoadedNoteskins.set(skinName, handle);
		}

		var skinLen = currentLoadedNoteskins.keys.length;
		var cachedLen = textureCache != null ? textureCache.length : 0;
		trace('NoteskinManager.init: $skinLen skin(s) — $cachedLen cached, ${skinLen - cachedLen} parked');

		trace('NoteskinManager.init: per-skin summary:');
		for (name in currentLoadedNoteskins.keys) {
			var h = currentLoadedNoteskins.get(name);
			if (h != null) {
				trace('  "$name" -> texUnit=${h.texUnit}, loaded=${h.loaded}, key="${h.textureKey}"');
			}
		}
	}

	static function registerTexture(texture:Texture):Int {
		if (textureCache == null)
			textureCache = [];
		textureCache.push(texture);
		return textureCache.length - 1;
	}

	static function get(skinName:String):NoteskinHandle {
		var handle = currentLoadedNoteskins.get(skinName);
		if (handle == null)
			return null;

		if (!handle.loaded) {
			trace('NoteskinManager.get: "$skinName" is parked — loaded=false, texUnit falls back to 0');
		}
		return handle;
	}

	static function disposeAll() {
		if (currentLoadedNoteskins != null) {
			for (name in currentLoadedNoteskins.keys) {
				var handle = currentLoadedNoteskins.get(name);
				if (handle != null && handle.loaded && handle.textureKey != null && handle.textureKey != "") {
					try {
						TextureSystem.disposeTexture(handle.textureKey);
					} catch (e) {}
					handle.dispose();
				}
			}
		}
		textureCache = null;
		currentLoadedNoteskins = new FakeStringMap<NoteskinHandle>();
		trace('NoteskinManager.disposeAll: dropped all skins + textures + textureCache');
	}

	static function disposeSkin(skinName:String) {
		var handle = currentLoadedNoteskins.get(skinName);
		if (handle == null)
			return;

		if (handle.loaded && handle.textureKey != null && handle.textureKey != "") {
			try {
				TextureSystem.disposeTexture(handle.textureKey);
			} catch (e) {
				trace('NoteskinManager.disposeSkin: disposeTexture failed for "$skinName": $e');
			}
		}

		handle.dispose();
		trace('NoteskinManager.disposeSkin: disposed "$skinName"');
	}
}
