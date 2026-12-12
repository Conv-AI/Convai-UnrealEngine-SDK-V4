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
        """Open My Library inside this editor and restore Epic's saved session."""
        fab.open_library()
        return "Fab tab requested. Allow sign-in to finish before checking the account."

    @tool_call
    @staticmethod
    def check_fab_account(expected_name: str = "") -> str:
        """Check the current session against an optional Epic display name supplied by the user."""
        return json.dumps(fab.account_status(expected_name))

    @tool_call
    @staticmethod
    def sign_in_to_fab() -> str:
        """Open Epic's account portal on request. Wait for the user to sign in themselves."""
        fab.sign_in()
        return "Sign-in requested. Ask the user to finish in Epic, then check the library again."

    @tool_call
    @staticmethod
    def search_fab_library(text: str = "", cursor: str = "") -> str:
        """Search one page of the signed-in Unreal library by title. Follow next even for empty pages."""
        return json.dumps(fab.search(text, cursor), ensure_ascii=False)

    @tool_call
    @staticmethod
    def add_fab_pack(asset_id: str, cursor: str = "") -> str:
        """Request a selected compatible Windows pack using its search page cursor. Check assets after download."""
        return json.dumps(fab.add_pack(asset_id, cursor), ensure_ascii=False)


registration = Registration([ConvaiFabTools])
