package;

import Main;

@:access(lime.app.Application)
@:access(lime.system.System)

@:dox(hide) class ApplicationMain
{
	public static function main()
	{
		lime.system.System.__registerEntryPoint("fopv", create);

		#if (!html5 || munit)
		create(null);
		#end
	}

	public static function create(config:Dynamic):Void
	{
		#if !disable_preloader_assets
		ManifestResources.init(config);
		#end

		#if (lime_cffi && !macro && !flash && !html5)
		#end

		#if !munit
		var app = new Main();
		app.meta.set("build", "2650");
		app.meta.set("company", "Jeremiah O. - VeryExcited");
		app.meta.set("file", "fopv");
		app.meta.set("name", "Funkin' View");
		app.meta.set("packageName", "funkin.view");
		app.meta.set("version", "0.9.4");

		#if !flash
		
		var attributes:lime.ui.WindowAttributes =
			{
				allowHighDPI: false,
				alwaysOnTop: false,
				borderless: false,
				display: 0,
				element: null,
				frameRate: 60,
				
				#if !web fullscreen: false, #end
				height: 720,
				hidden: #if munit true #else false #end,
				maximized: false,
				minimized: false,
				parameters: {},
				resizable: true,
				title: "Funkin' View",
				transparent: null,
				width: 1280,
				x: null,
				y: null,
			};

		attributes.context =
			{
				antialiasing: 0,
				background: null,
				colorDepth: 32,
				depth: true,
				hardware: true,
				#if html5 preserveDrawingBuffer: false, #end
				stencil: true,
				type: null,
				vsync: false,
				vsyncMode: null
			};

		if (app.window == null)
		{
			if (config != null)
			{
				for (field in Reflect.fields(config))
				{
					if (Reflect.hasField(attributes, field))
					{
						Reflect.setField(attributes, field, Reflect.field(config, field));
					}
					else if (Reflect.hasField(attributes.context, field))
					{
						Reflect.setField(attributes.context, field, Reflect.field(config, field));
					}
				}
			}

			#if sys
			lime.system.System.__parseArguments(attributes);
			#end
		}

		var window = app.createWindow(attributes);
		#if (lime_cffi && sys)
		// Said at once here; other templates' applications say it as they start (#2606)
		if (window == null && app.window == null)
		{
			@:privateAccess app.__failFirstWindow();
			return;
		}
		#end
		#if (linux && sys)
		var iconPath = lime.system.System.applicationDirectory + "/icon.png";
		if (sys.FileSystem.exists(iconPath))
		{
			var icon = lime.graphics.Image.fromFile(iconPath);
			if (icon != null && app.window != null)
			{
				app.window.setIcon(icon);
			}
		}
		#end
		
		#elseif air
		app.window.title = "Funkin' View";
		#else
		app.window.context.attributes.background = null;
		app.window.frameRate = 60;
		#end
		#end

		// preloader.create ();

		#if !disable_preloader_assets
		for (library in ManifestResources.preloadLibraries)
		{
			app.preloader.addLibrary(library);
		}

		for (name in ManifestResources.preloadLibraryNames)
		{
			app.preloader.addLibraryName(name);
		}
		#end

		app.preloader.load();

		#if !munit
		start(app);
		#end
	}

	public static function start(app:lime.app.Application = null):Void
	{
		#if !munit

		var result = app.exec();

		#if (sys && !ios && !nodejs && !webassembly)
		lime.system.System.exit(result);
		#end

		#else

		new Main();

		#end
	}

	@:noCompletion @:dox(hide) public static function __init__()
	{
		var init = lime.app.Application;

		#if neko
		// Copy from https://github.com/HaxeFoundation/haxe/blob/development/std/neko/_std/Sys.hx#L164
		// since Sys.programPath () isn't available in __init__
		var sys_program_path =
			{
				var m = neko.vm.Module.local().name;
				try
				{
					sys.FileSystem.fullPath(m);
				}
				catch (e:Dynamic)
				{
					// maybe the neko module name was supplied without .n extension...
					if (!StringTools.endsWith(m, ".n"))
					{
						try
						{
							sys.FileSystem.fullPath(m + ".n");
						}
						catch (e:Dynamic)
						{
							m;
						}
					}
					else
					{
						m;
					}
				}
			};

		var loader = new neko.vm.Loader(untyped $loader);
		loader.addPath(haxe.io.Path.directory(#if (haxe_ver >= 3.3) sys_program_path #else Sys.executablePath() #end));
		loader.addPath("./");
		loader.addPath("@executable_path/");
		#end
	}
}
