"""On-demand Fab UE library access inside the signed-in Unreal Editor."""
import base64
import json
import re
import time
import urllib.error
import urllib.parse
import urllib.request

import unreal


class _NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def _api():
    cls = unreal.load_class(None, "/Script/Fab.FabBrowserApi")
    if not cls:
        raise RuntimeError("Enable Epic's Fab plugin and restart the editor.")
    return unreal.get_default_object(cls)


def open_library():
    """Open Fab via the same default route as the editor toolbar."""
    # The plugin remaps web deep links into its own routes. On UE 5.9 the
    # public library URL lands on an error page. Use the native entry point.
    _api().call_method("OpenInNewTab", args=("",))


def sign_in():
    """Ask Epic to show its own account portal. Never log out or collect credentials."""
    _api().call_method("Login")


def _session():
    # Never expose the session, redirects, raw responses or CDN links to MCP.
    token = _api().call_method("GetAuthToken")
    if not token:
        raise RuntimeError("Epic native session unavailable. Use open_fab_library once and retry "
                           "check_fab_account after loading. If still unavailable, use sign_in_to_fab once "
                           "and ask the user to finish in Epic. If My Library already works in the editor, "
                           "ask the user to add the chosen pack there.")
    try:
        claims = json.loads(base64.urlsafe_b64decode(token.split(".")[1] + "==="))
        account = claims["sub"]
        if not re.fullmatch("[0-9a-fA-F]{32}", account):
            raise ValueError
    except (IndexError, TypeError, ValueError, KeyError):
        raise RuntimeError("Unsupported Fab session. Ask the user to check My Library in Unreal.") from None
    expires = claims.get("exp")
    if expires is not None and (not isinstance(expires, (int, float)) or expires <= time.time()):
        raise RuntimeError("Native Fab session expired. Use sign_in_to_fab once and ask the user to finish in Epic.")
    return token, account, claims.get("dn")


def account_status(expected_name=""):
    """Check an optional Epic display name without returning account identifiers."""
    try:
        _, _, name = _session()
    except RuntimeError as error:
        return {"status": "needs_attention", "message": str(error),
                "libraryAccess": "unverified", "downloadAccess": "unverified",
                "editorLibrary": "unverified"}
    if expected_name and not name:
        return {"status": "confirm_account"}
    if expected_name and expected_name.strip().casefold() != name.casefold():
        return {"status": "different_account"}
    return {"status": "session_present", "libraryAccess": "unverified", "downloadAccess": "unverified"}


def _request(path, body=None):
    token, account, _ = _session()
    url = "https://www.fab.com/e/" + path.replace("{account}", account)
    headers = {"Authorization": "Bearer " + token, "Accept": "application/json",
               "User-Agent": "UnrealEngine/" + unreal.SystemLibrary.get_engine_version().split("-")[0]
                             + " Windows/Win64 ConvaiEditor/1.0"}
    if body is not None:
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=json.dumps(body).encode() if body is not None else None,
                                 headers=headers)
    try:
        with urllib.request.build_opener(_NoRedirect()).open(req, timeout=10) as response:
            return json.load(response)
    except urllib.error.HTTPError as error:
        if error.code == 401:
            raise RuntimeError("Fab HTTP 401. Use sign_in_to_fab once and ask the user to finish in Epic.") from None
        if error.code == 403:
            raise RuntimeError("Fab HTTP 403. Ask the user to check the Epic account and any message in Fab. "
                               "Library access does not establish download permission. "
                               "For a stale session use sign_in_to_fab once. Only the user may accept terms.") from None
        raise RuntimeError(f"Fab returned HTTP {error.code}. Ask the user to check My Library in Unreal.") from None
    except (OSError, ValueError):
        raise RuntimeError("Fab library unavailable. Retry in Unreal.") from None


def _page(cursor):
    query = {"count": 100}
    if cursor:
        query["cursor"] = cursor
    page = _request("accounts/{account}/ue/library?" + urllib.parse.urlencode(query))
    if not isinstance(page.get("results"), list):
        raise RuntimeError("Unrecognized Fab library response.")
    return page["results"], (page.get("cursors") or {}).get("next")


def _versions(row):
    version = "UE_" + ".".join(unreal.SystemLibrary.get_engine_version().split(".")[:2])
    return [v for v in row.get("projectVersions") or [] if version in (v.get("engineVersions") or [])
            and v.get("artifactId") and (not v.get("targetPlatforms") or
            {"Windows", "Win64"}.intersection(v["targetPlatforms"]))]


def _install_route(kind, versions):
    if kind == "COMPLETE_PROJECT":
        return "createProject", ("Ask the user to download this title via Epic Games Launcher > Unreal Engine > Library > "
                "Fab Library > Create Project and share the .uproject path for selective migration.")
    if kind != "ASSET_PACK":
        return "checkType", "Check the listing type in Fab. This is not a content pack."
    if len(versions) == 1:
        return "addPack", "Use add_fab_pack or the native Fab installer."
    return "checkNative", ("No unique exact engine match. Check SearchFabMyLibrary installOptions first. "
            "If blocked, ask the user to add this title manually via Fab > My Library > Add to Project if offered.")


def search(text="", cursor=None):
    """One page of owned UE products. Continue with next even on zero matches."""
    rows, next_page = _page(cursor)
    matches = []
    routes = {}
    for row in rows:
        title = row.get("title") or ""
        if text.casefold() in title.casefold():
            kind = row.get("distributionMethod")
            versions = _versions(row)
            key, route = _install_route(kind, versions)
            routes[key] = route
            matches.append(dict(title=title, id=row["assetId"], kind=kind,
                                compatible=bool(versions), installRoute=key))
    return dict(scope="Fab UE products only", scanned=len(rows), items=matches, next=next_page,
                routes=routes)


def _delivery(info):
    def trusted(url):
        parsed = urllib.parse.urlsplit(url)
        return (parsed.scheme == "https" and parsed.hostname and not parsed.username
                and parsed.hostname.endswith((".epicgames.com", ".epicgamescdn.com",
                                              ".akamaized.net", ".cloudfront.net", ".fastly.net"))
                and "," not in url and not any(c.isspace() for c in url))
    bases = [url.rstrip("/") for url in info.get("distributionPointBaseUrls", [])
             if trusted(url) and not urllib.parse.urlsplit(url).query]
    for point in info.get("distributionPoints", []):
        url = point.get("manifestUrl") or ""
        if trusted(url) and any(url.startswith(base + "/") for base in bases):
            return url, bases
    raise RuntimeError("No matching manifest and CDN.")


def add_pack(asset_id, cursor=None):
    """Request a selected Windows UE asset pack through Fab. Verify imported assets afterwards."""
    rows, _ = _page(cursor)
    selected = [r for r in rows if r.get("assetId") == asset_id and asset_id]
    if len(selected) != 1:
        raise RuntimeError("Select one owned item from this page. Check the search cursor.")
    row = selected[0]
    versions = _versions(row)
    kind = row.get("distributionMethod")
    if kind != "ASSET_PACK" or len(versions) != 1:
        _, route = _install_route(kind, versions)
        raise RuntimeError(f"{row['title']}. {route}")
    try:
        return _request_pack(row, versions[0]["artifactId"])
    except RuntimeError as error:
        raise RuntimeError(f"{row['title']}. {error} If blocked and no import is active, ask the user "
                           "to download it manually via My Library > Add to Project or Epic Games Launcher "
                           "> Fab Library > Add to Project for the target project.") from None


def _request_pack(row, artifact):
    asset_id = row["assetId"]
    result = _request("artifacts/" + urllib.parse.quote(artifact, safe="") + "/manifest",
                      {"item_id": asset_id, "namespace": row["assetNamespace"], "platform": "Windows"})
    infos = [i for i in result.get("downloadInfo", []) if i.get("artifactId") == artifact]
    if len(infos) != 1:
        raise RuntimeError("Fab did not return the selected build.")
    url, bases = _delivery(infos[0])
    try:
        bridge_class = unreal.load_class(None, "/Script/ConvaiToolset.ConvaiFabImportBridge")
        bridge = unreal.get_default_object(bridge_class)
        accepted = bridge.call_method("RequestFabAssetPack", args=(
            asset_id, row["title"], row["assetNamespace"], row.get("listingType") or "", url, bases))
    except Exception:
        accepted = False
    if not accepted:
        raise RuntimeError("Fab did not confirm the import request.")
    return {"status": "requested", "title": row["title"]}
