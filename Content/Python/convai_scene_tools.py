"""Author levels, guide objects and visitor turns through native Unreal and Convai APIs."""
import json
from pathlib import Path
import re

import unreal
from toolset_registry import tool_call
from toolset_registry.registration import Registration


def editor_state():
    saving = unreal.EditorLoadingAndSavingUtils
    return {
        "playing": bool(unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_game_world()),
        "dirtyMaps": sorted(str(p.get_path_name()) for p in saving.get_dirty_map_packages()),
        "dirtyAssets": sorted(str(p.get_path_name()) for p in saving.get_dirty_content_packages()),
    }


def create_level(path, template=None):
    if not re.fullmatch(r"/Game/(?:[A-Za-z0-9_]+/)*[A-Za-z0-9_]+", path):
        raise ValueError("Use a new /Game package path without an extension.")
    root = Path(unreal.Paths.convert_relative_path_to_full(unreal.Paths.project_content_dir())).resolve()
    target = (root / path[len("/Game/"):]).with_suffix(".umap")
    if not target.resolve().is_relative_to(root):
        raise ValueError("The destination leaves project Content.")
    if target.exists() or target.with_suffix(".uasset").exists() or unreal.EditorAssetLibrary.does_asset_exist(path):
        raise ValueError("Package already exists. Open it or choose a new name.")
    state = editor_state()
    if any(state.values()):
        raise RuntimeError("Cannot switch maps. Preserve unsaved work. " + json.dumps(state))
    levels = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
    if template is None:
        created = levels.new_level(path)
    else:
        if not re.fullmatch(r"/[A-Za-z0-9_]+/(?:[A-Za-z0-9_]+/)*[A-Za-z0-9_]+", template):
            raise ValueError("Use the source map's mounted package path without an extension.")
        registry = unreal.AssetRegistryHelpers.get_asset_registry()
        assets = registry.get_assets_by_package_name(template)
        if not assets:
            registry.scan_paths_synchronous([template.rsplit("/", 1)[0]])
            assets = registry.get_assets_by_package_name(template)
        if not any(str(data.asset_class_path.asset_name) == "World" for data in assets or []):
            raise ValueError("The source package must be a registered World asset.")
        created = levels.new_level_from_template(path, template)
    if not created:
        raise RuntimeError("Unreal could not create the level. Check the editor log.")
    active = levels.get_current_level().get_outermost().get_name()
    if active != path or not target.is_file() or not target.stat().st_size:
        raise RuntimeError("The active map and saved package could not be verified. Inspect before retrying.")
    return active


def bridge_metahuman_requirements():
    """Check the modules that serialize legacy Bridge face and body animation before asset load."""
    required_plugins = ["LiveLink"]
    live_link_modules = ("LiveLink", "LiveLinkAnimationCore", "LiveLinkGraphNode")
    enabled = set(unreal.PluginBlueprintLibrary.get_enabled_plugin_names())
    missing_plugins = [name for name in required_plugins if name not in enabled]
    missing_modules = [name for name in live_link_modules if unreal.find_object(None, "/Script/" + name) is None]
    return dict(ready=not (missing_plugins or missing_modules), requiredPlugins=required_plugins,
                missingPlugins=missing_plugins, missingModules=missing_modules)


def bridge_character_inventory(library_root="", limit=80):
    """List existing Bridge downloads without loading assets or contacting Epic."""
    import os
    if not isinstance(limit, int) or not 1 <= limit <= 200:
        raise ValueError("Choose a limit between 1 and 200.")
    if library_root:
        root = Path(library_root).expanduser()
        if not root.is_absolute():
            raise ValueError("Provide the absolute Megascans Library folder.")
    else:
        documents = Path.home() / "Documents"
        if os.name == "nt":
            import winreg
            try:
                with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as key:
                    documents = Path(os.path.expandvars(winreg.QueryValueEx(key, "Personal")[0]))
            except OSError:
                pass
        root = documents / "Megascans Library"
    root = root.resolve()
    cache = root / "Downloaded" / "UAssets"
    result = dict(library=str(root), available=cache.is_dir(), candidates=[], truncated=False,
                  preflight=bridge_metahuman_requirements())
    if not result["available"]:
        return result
    # Legacy Bridge downloads contain one assembly tier per folder. Keep Common and the avatar paired.
    for directory in sorted(cache.glob("*/Tier*/asset_ue/MetaHumans"), key=lambda p: str(p).casefold()):
        if not directory.resolve().is_relative_to(root):
            continue
        for folder in sorted(directory.iterdir(), key=lambda p: p.name.casefold()):
            if folder.name.casefold() == "common" or not folder.is_dir():
                continue
            bp = folder / ("BP_" + folder.name + ".uasset")
            common = directory / "Common"
            if not bp.is_file() or not bp.resolve().is_relative_to(root):
                continue
            if len(result["candidates"]) >= limit:
                result["truncated"] = True
                return result
            result["candidates"].append(dict(name=folder.name, tier=directory.parent.parent.name,
                blueprint=str(bp), metaHumansFolder=str(directory), hasCommon=common.is_dir() and common.resolve().is_relative_to(root)))
    return result


def guide_api():
    api = getattr(unreal, "ConvaiGuideLibrary", None)
    if api is None:
        raise RuntimeError("This editor build lacks the Convai Scene Tagging editor bridge.")
    return api


def placed_actor(path):
    if not path or ":" not in path:
        raise ValueError("Supply the exact level actor path, not its display label.")
    actor = unreal.find_object(None, path, type=unreal.Actor)
    if not isinstance(actor, unreal.Actor) or actor.get_path_name() != path:
        raise ValueError("Actor is not loaded in this level. Refresh the actor list.")
    return actor


def review_scope(actor_paths):
    paths = json.loads(actor_paths)
    if not isinstance(paths, list) or not paths or any(not isinstance(p, str) or not p.strip() for p in paths):
        raise ValueError("Provide a nonempty JSON array of actor paths.")
    return [placed_actor(path) for path in dict.fromkeys(paths)]


def object_details(component):
    entry = component.get_editor_property("object_entry")
    return {"component": component.get_path_name(),
            "name": str(entry.get_editor_property("name")),
            "description": str(entry.get_editor_property("description"))}


def inspect_subject(actor):
    """Report direct component ownership only. Do not traverse attachments or load packages."""
    meshes = []
    for component in actor.get_components_by_class(unreal.StaticMeshComponent):
        mesh = component.get_editor_property("static_mesh")
        meshes.append((component, mesh))
    for component in actor.get_components_by_class(unreal.SkeletalMeshComponent):
        meshes.append((component, component.get_skeletal_mesh_asset()))
    assets = [{"component": component.get_name(), "asset": mesh.get_path_name() if mesh else None}
              for component, mesh in meshes]
    objects = actor.get_components_by_class(unreal.ConvaiObjectComponent)
    return {
        "actor": actor.get_path_name(),
        "class": actor.get_class().get_path_name(),
        "meshCount": len(assets),
        "basicShapeCount": sum((item["asset"] or "").startswith("/Engine/BasicShapes/") for item in assets),
        "unassignedCount": sum(item["asset"] is None for item in assets),
        "meshes": assets[:50],
        "truncated": len(assets) > 50,
        "convaiObjects": [component.get_path_name() for component in objects],
        "objectDetails": [object_details(component) for component in objects],
    }


def selected_subjects():
    """Snapshot the selection once. Only an explicit later review can send images."""
    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_selected_level_actors()
    if not actors:
        raise ValueError("Select the intended subject actors in the level before inspecting them.")
    subjects = [inspect_subject(actor) for actor in actors]
    return {"actorPaths": [subject["actor"] for subject in subjects], "subjects": subjects}


def send_play_text(text, player_index=0):
    """Submit one visitor turn through a possessed local player's existing Convai session."""
    if not text.strip() or player_index < 0:
        raise ValueError("Provide a visitor question and a local player index.")
    world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_game_world()
    if not world:
        raise RuntimeError("Start Play and connect the visitor first.")
    controller = unreal.GameplayStatics.get_player_controller(world, player_index)
    pawn = unreal.GameplayStatics.get_player_pawn(world, player_index) if controller else None
    if not pawn:
        raise RuntimeError("This local player has no possessed pawn.")
    components = [component for actor in (pawn, controller)
                  for component in actor.get_components_by_class(unreal.ConvaiPlayerComponent)]
    if len(components) != 1:
        raise RuntimeError("Expected one Convai Player component on the possessed pawn or its controller.")
    player = components[0]
    # SendText uses the player's current connection. It does not select a destination chatbot.
    player.send_text(None, text)
    return {"submitted": True, "player": player.get_path_name(), "transport": "typed"}


@unreal.uclass()
class ConvaiSceneTools(unreal.ToolsetDefinition):
    """Create levels and author interactive scene objects in the current editor world."""

    @tool_call
    @staticmethod
    def get_editor_state() -> str:
        """Report active Play and unsaved maps/assets before a level change or restart. Makes no changes."""
        return json.dumps(editor_state())

    @tool_call
    @staticmethod
    def send_play_text(text: str, player_index: int = 0) -> str:
        """Send one real typed visitor turn to the current Convai session in Play. Check for a reply separately."""
        return json.dumps(send_play_text(text, player_index))

    @tool_call
    @staticmethod
    def start_play_review(actor_path: str = "", frame_count: int = 16, wait_for_power: bool = False) -> str:
        """Capture 2-32 local Play viewport images at up to 8 Hz with chatbot scores and power. Use the exact PIE actor path for multiple characters. Optionally wait for playback after the first frame. No audio or uploads."""
        import convai_play_review
        return json.dumps(convai_play_review.start(actor_path, frame_count, wait_for_power))

    @tool_call
    @staticmethod
    def read_play_review() -> str:
        """Check busy, error, captured count and local images. Visually compare rest, peak power and contrasting emotions. Scores alone cannot prove a visible change."""
        import convai_play_review
        return json.dumps(convai_play_review.read())

    @tool_call
    @staticmethod
    def create_blank_level(package_path: str) -> str:
        """Create and open a new saved /Game map. Refuses overwrites, dirty packages and active Play."""
        return create_level(package_path)


    @tool_call
    @staticmethod
    def create_level_from_template(source_map: str, new_package_path: str) -> str:
        """Start from an existing environment map. Opens a new saved /Game level with Unreal's template operation; leaves the source unchanged. Refuses overwrites, unsaved work and Play."""
        return create_level(new_package_path, source_map)

    @tool_call
    @staticmethod
    def list_bridge_metahumans(library_root: str = "", limit: int = 80) -> str:
        """Find local Bridge MetaHumans and check running editor prerequisites. Before importing or loading an assembled Bridge Blueprint, resolve missing plugins and verify the preflight is ready. No downloads, imports or license check."""
        return json.dumps(bridge_character_inventory(library_root, limit))

    @tool_call
    @staticmethod
    def check_bridge_metahuman_requirements() -> str:
        """Verify that this editor has loaded the Live Link modules used by legacy Bridge MetaHumans. Check before loading or editing a Bridge Blueprint and after a plugin restart. Makes no changes."""
        return json.dumps(bridge_metahuman_requirements())

    @tool_call
    @staticmethod
    def inspect_scene_subjects(actor_paths: str) -> str:
        """Inspect a JSON array of exact actor paths locally. Check class, directly owned static and skeletal meshes (first 50 per actor), basic shape counts and Convai Object names and descriptions. Recheck objectDetails after reopening. Verify in Play separately."""
        return json.dumps([inspect_subject(actor) for actor in review_scope(actor_paths)])

    @tool_call
    @staticmethod
    def inspect_selected_subjects() -> str:
        """Inspect the current level selection locally. Check owners and meshes. Pass the approved actorPaths as a JSON array to review_guide_objects to retry only those subjects. No images sent."""
        return json.dumps(selected_subjects())

    @tool_call
    @staticmethod
    def review_guide_objects(actor_paths: str, vision_character_id: str, context: str = "") -> str:
        """Require approval to send these project object images to Convai Vision. Reuse a project decision covering setup. Use the subjects' own actor paths as a JSON array and a Vision-enabled character. Does not apply components."""
        return guide_api().review_objects(review_scope(actor_paths), vision_character_id, context)

    @tool_call
    @staticmethod
    def read_guide_review() -> str:
        """Read the current tool review. Check busy, source, errors and suggested text against the scene."""
        return guide_api().read_review()

    @tool_call
    @staticmethod
    def apply_guide_object(actor_path: str, display_name: str, description: str) -> str:
        """Apply a reviewed or manual description using Auto Tagger's undoable component workflow. Returns the component path. Preserves manually authored components."""
        return guide_api().apply_object(placed_actor(actor_path), display_name, description)

    @tool_call
    @staticmethod
    def generate_standing_points(actor_path: str, component_path: str) -> str:
        """Generate visible standing points on built navigation for this actor's Convai Object. Keeps existing points. Verify the guide can reach them in Play."""
        actor = placed_actor(actor_path)
        for component in actor.get_components_by_class(unreal.ConvaiObjectComponent):
            if component.get_path_name() == component_path:
                return guide_api().generate_standing_points(component)
        raise ValueError("The selected Convai Object component does not belong to this actor.")


registration = Registration([ConvaiSceneTools])
