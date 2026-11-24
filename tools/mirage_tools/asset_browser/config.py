"""Asset browser filters, columns, and display limits."""

MAX_ROWS = 5000
MAX_USERS = 500
MAX_UPSCALE = 8
KINDS = ["All", "Texture", "Sound", "Mesh", "Animation", "Material"]
_LIGHTMAP = "(class like '%LightMap%' or class like 'ShadowMap%')"
# Texture types: the SQL that picks them (normal maps by their compression, or named _N like the rest)
TEXTURE_TYPES = {
    "Any texture": None,
    "Normal maps": r"(info like '%TC_Normalmap%' or full like '%\_N' escape '\')",
    "Diffuse (_D)": r"full like '%\_D' escape '\'",
    "Specular (_S)": r"full like '%\_S' escape '\'",
    "Without lightmaps": f"not {_LIGHTMAP}",
    "Lightmaps, shadow maps": _LIGHTMAP,
    "Cube maps": "class = 'TextureCube'",
}
COLUMNS = ["Name", "Kind", "Class", "Summary", "Read from", "Size"]
