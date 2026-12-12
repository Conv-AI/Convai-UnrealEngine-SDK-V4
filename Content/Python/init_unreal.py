"""Register only when Unreal's optional editor toolset registry is installed."""
import unreal

if hasattr(unreal, "ToolsetDefinition"):
    try:
        import convai_fab_tools
        convai_fab_tools.registration.register()
    except ImportError as error:
        unreal.log_warning("Convai Fab tools unavailable: " + str(error))

    try:
        import convai_scene_tools
        convai_scene_tools.registration.register()
    except ImportError as error:
        unreal.log_warning("Convai scene tools unavailable: " + str(error))
