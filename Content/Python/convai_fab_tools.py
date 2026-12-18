"""Fab actions available through Unreal's existing MCP toolset registry."""
import json

import unreal
from toolset_registry import tool_call
from toolset_registry.registration import Registration

import convai_fab as fab


@unreal.uclass()
class ConvaiFabTools(unreal.ToolsetDefinition):
    """Discover owned Unreal products, restore Fab sign-in and request a selected asset pack."""

    @tool_call
    @staticmethod
    def open_fab_library() -> str:
        """Request the native Fab panel. Recheck native access after loading."""
        fab.open_library()
        return ("Fab panel requested. Retry check_fab_account after loading. If only the embedded library "
                "works, ask the user to add the chosen pack from My Library. If the panel did not open, "
                "direct them to Content Browser > Fab.")

    @tool_call
    @staticmethod
    def check_fab_account(expected_name: str = "") -> str:
        """Check the native Epic session. Verify library access with search_fab_library and imports in the project."""
        return json.dumps(fab.account_status(expected_name))

    @tool_call
    @staticmethod
    def sign_in_to_fab() -> str:
        """Request Epic sign-in once. Wait for the user if a request is pending."""
        fab.sign_in()
        return "Sign-in requested. Ask the user to finish in Epic, then retry check_fab_account and search_fab_library."

    @tool_call
    @staticmethod
    def search_fab_library(text: str = "", cursor: str = "") -> str:
        """Search owned titles. Follow next through empty pages. Look up each installRoute in routes.
        compatible means a matching engine version only. Check native installOptions before ruling out a pack.
        """
        return json.dumps(fab.search(text, cursor), ensure_ascii=False)

    @tool_call
    @staticmethod
    def add_fab_pack(asset_id: str, cursor: str = "") -> str:
        """Request a selected compatible Windows pack using its search page cursor. Check assets after download."""
        result = fab.add_pack(asset_id, cursor)
        result["nextStep"] = ("Pending. Check progress and imported assets for this title. Never repeat an active "
                              "download. If progress is unclear, ask the user to check Fab. On failure, ask them "
                              "to add this pack manually to the target project before substituting.")
        return json.dumps(result, ensure_ascii=False)


registration = Registration([ConvaiFabTools])
