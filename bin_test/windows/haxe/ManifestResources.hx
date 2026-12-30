package;

import haxe.io.Bytes;
import haxe.io.Path;
import lime.utils.AssetBundle;
import lime.utils.AssetLibrary;
import lime.utils.AssetManifest;
import lime.utils.Assets;

#if sys
import sys.FileSystem;
#end

#if disable_preloader_assets
@:dox(hide) class ManifestResources {
	public static var preloadLibraries:Array<Dynamic>;
	public static var preloadLibraryNames:Array<String>;
	public static var rootPath:String;

	public static function init (config:Dynamic):Void {
		preloadLibraries = new Array ();
		preloadLibraryNames = new Array ();
	}
}
#else
@:access(lime.utils.Assets)


@:keep @:dox(hide) class ManifestResources {


	public static var preloadLibraries:Array<AssetLibrary>;
	public static var preloadLibraryNames:Array<String>;
	public static var rootPath:String;


	public static function init (config:Dynamic):Void {

		preloadLibraries = new Array ();
		preloadLibraryNames = new Array ();

		rootPath = null;

		if (config != null && Reflect.hasField (config, "rootPath")) {

			rootPath = Reflect.field (config, "rootPath");

			if(!StringTools.endsWith (rootPath, "/")) {

				rootPath += "/";

			}

		}

		if (rootPath == null) {

			#if (ios || tvos)
			rootPath = "assets/";
			#elseif android
			rootPath = "";
			#elseif (emscripten || webassembly)
			rootPath = "";
			#elseif (console || sys)
			rootPath = lime.system.System.applicationDirectory;
			#else
			rootPath = "./";
			#end

		}

		#if (openfl && !flash && !display)
		openfl.text.Font.registerFont (__ASSET__OPENFL__assets_fonts_ttfs_inconsolata_ttf);
		openfl.text.Font.registerFont (__ASSET__OPENFL__assets_fonts_ttfs_unispace_ttf);
		openfl.text.Font.registerFont (__ASSET__OPENFL__assets_fonts_ttfs_vcr_ttf);
		
		#end

		var data, manifest, library, bundle;

		Assets.libraryPaths["default"] = rootPath + "manifest/default.json";
		

		library = Assets.getLibrary ("default");
		if (library != null) preloadLibraries.push (library);
		else preloadLibraryNames.push ("default");
		

	}


}

#if !display
#if flash

@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_alphabettext_chardata_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_alphabettext_data_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_alphabettext_sheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_conductor_beat_wav extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_conductor_measure_wav extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_data_chapters_chapter1_data_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_data_chapters_chapter1_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_data_chapters_chapterlist_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_data_options_default_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_data_story_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_death_fnf_loss_end_vanilla_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_death_fnf_loss_music_vanilla_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_death_fnf_loss_sfx_vanilla_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_fonts_ofl_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_fonts_readme_md extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_inconsolata_ttf extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_unispace_ttf extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_vcr_ttf extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_fpscounterconcept_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_bf_chardata_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_bf_data_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_bf_sheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_bfsgwlfnf_animation_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_bfsgwlfnf_chardata_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_bfsgwlfnf_spritemap1_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_bfsgwlfnf_spritemap1_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_dad_chardata_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_dad_data_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_dad_sheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_gf_animation_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_gf_chardata_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_gf_spritemap1_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_gf_spritemap1_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_pshaggy_chardata_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_pshaggy_data_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_characters_pshaggy_sheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_mainmenu_chardata_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_mainmenu_data_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_mainmenu_menubg_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_mainmenu_sheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_noteskins_default_data_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_noteskins_default_sheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_noteskins_default_sheet_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_noteskins_gui_buttons_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_noteskins_gui_buttons_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_noteskins_note_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_readme_md extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_countdown_go_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_countdown_note_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_countdown_ready_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_countdown_set_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_countdown_sheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_hbsheet_dds extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_hbsheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_healthbarconfig_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_icondata_xml extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_pauseoptionshiz_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_pausescreensheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_storymodesheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_timebarconfig_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_uisheet_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_uisheet_psd extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_images_ui_uisheet_old_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_a_random_bambi_fantrack_chart_zip extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_a_random_bambi_fantrack_header_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_a_random_bambi_fantrack_inst_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_ao_test_chart_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_ao_test_header_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_bopeebo_chart_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_bopeebo_header_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_bopeebo_inst_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_bopeebo_voices_opponent_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_bopeebo_voices_player_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_god_eater_chart_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_god_eater_events_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_god_eater_header_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_god_eater_inst_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_god_eater_voices_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_sustain_test_chart_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_sustain_test_header_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_termination_chart_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_termination_events_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_termination_header_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_termination_inst_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_termination_voices_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_tremendous_chart_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_unpredictable_6_chart_json extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_unpredictable_6_events_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_unpredictable_6_header_txt extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_unpredictable_6_inst_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_unpredictable_6_voices_opponent_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_songs_unpredictable_6_voices_player_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_cancelmenu_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_confirmmenu_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_countdown_0_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_countdown_1_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_countdown_2_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_countdown_3_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_hitsound_wav extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_sounds_scrollmenu_ogg extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_stages_stage_spotlight_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_stages_stage_stageback_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_stages_stage_stagecurtains_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_stages_stage_stagefront_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_stages_stage_stage_light_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_stages_stage_lua extends null { }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_steptest_step_normal_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_close_button_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_limefriend_128_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_limefriend_16_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_limefriend_32_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_limefriend_64_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_wm_close_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_wm_maximize_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__assets_system_wm_minimize_png extends flash.display.BitmapData { public function new () { super (0, 0, true, 0); } }
@:keep @:bind @:noCompletion #if display private #end class __ASSET__manifest_default_json extends null { }


#elseif (desktop || cpp)


@:keep @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_inconsolata_ttf extends lime.text.Font { public function new () { __fontPath = ManifestResources.rootPath + "assets/fonts/ttfs/inconsolata.ttf"; name = "Inconsolata SemiBold"; super (); }}
@:keep @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_unispace_ttf extends lime.text.Font { public function new () { __fontPath = ManifestResources.rootPath + "assets/fonts/ttfs/unispace.ttf"; name = "Unispace-Bold"; super (); }}
@:keep @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_vcr_ttf extends lime.text.Font { public function new () { __fontPath = ManifestResources.rootPath + "assets/fonts/ttfs/vcr.ttf"; name = "VCR OSD Mono"; super (); }}


#else

@:keep @:expose('__ASSET__assets_fonts_ttfs_inconsolata_ttf') @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_inconsolata_ttf extends lime.text.Font { public function new () { #if !html5 __fontPath = "assets/fonts/ttfs/inconsolata.ttf"; #else ascender = null; descender = null; height = null; numGlyphs = null; underlinePosition = null; underlineThickness = null; unitsPerEM = null; #end name = "Inconsolata SemiBold"; super (); }}
@:keep @:expose('__ASSET__assets_fonts_ttfs_unispace_ttf') @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_unispace_ttf extends lime.text.Font { public function new () { #if !html5 __fontPath = "assets/fonts/ttfs/unispace.ttf"; #else ascender = null; descender = null; height = null; numGlyphs = null; underlinePosition = null; underlineThickness = null; unitsPerEM = null; #end name = "Unispace-Bold"; super (); }}
@:keep @:expose('__ASSET__assets_fonts_ttfs_vcr_ttf') @:noCompletion #if display private #end class __ASSET__assets_fonts_ttfs_vcr_ttf extends lime.text.Font { public function new () { #if !html5 __fontPath = "assets/fonts/ttfs/vcr.ttf"; #else ascender = null; descender = null; height = null; numGlyphs = null; underlinePosition = null; underlineThickness = null; unitsPerEM = null; #end name = "VCR OSD Mono"; super (); }}


#end

#if (openfl && !flash)

#if html5
@:keep @:expose('__ASSET__OPENFL__assets_fonts_ttfs_inconsolata_ttf') @:noCompletion #if display private #end class __ASSET__OPENFL__assets_fonts_ttfs_inconsolata_ttf extends openfl.text.Font { public function new () { name = "Inconsolata SemiBold"; super (); }}
@:keep @:expose('__ASSET__OPENFL__assets_fonts_ttfs_unispace_ttf') @:noCompletion #if display private #end class __ASSET__OPENFL__assets_fonts_ttfs_unispace_ttf extends openfl.text.Font { public function new () { name = "Unispace-Bold"; super (); }}
@:keep @:expose('__ASSET__OPENFL__assets_fonts_ttfs_vcr_ttf') @:noCompletion #if display private #end class __ASSET__OPENFL__assets_fonts_ttfs_vcr_ttf extends openfl.text.Font { public function new () { name = "VCR OSD Mono"; super (); }}

#else
@:keep @:expose('__ASSET__OPENFL__assets_fonts_ttfs_inconsolata_ttf') @:noCompletion #if display private #end class __ASSET__OPENFL__assets_fonts_ttfs_inconsolata_ttf extends openfl.text.Font { public function new () { __fontPath = ManifestResources.rootPath + "assets/fonts/ttfs/inconsolata.ttf"; name = "Inconsolata SemiBold"; super (); }}
@:keep @:expose('__ASSET__OPENFL__assets_fonts_ttfs_unispace_ttf') @:noCompletion #if display private #end class __ASSET__OPENFL__assets_fonts_ttfs_unispace_ttf extends openfl.text.Font { public function new () { __fontPath = ManifestResources.rootPath + "assets/fonts/ttfs/unispace.ttf"; name = "Unispace-Bold"; super (); }}
@:keep @:expose('__ASSET__OPENFL__assets_fonts_ttfs_vcr_ttf') @:noCompletion #if display private #end class __ASSET__OPENFL__assets_fonts_ttfs_vcr_ttf extends openfl.text.Font { public function new () { __fontPath = ManifestResources.rootPath + "assets/fonts/ttfs/vcr.ttf"; name = "VCR OSD Mono"; super (); }}

#end

#end
#end

#end