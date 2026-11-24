"""Offline material parameters, inheritance, and Lua export."""

from __future__ import annotations

import json
import math
from dataclasses import dataclass

from .catalog import Catalog

Color = tuple[float, float, float, float]
Value = float | Color | str
ParameterKey = tuple[str, str]
FLOAT_MAX = 3.4028234663852886e38


def parse_value(kind: str, text: str) -> Value:
    if kind == "Texture":
        return "" if text.strip().casefold() == "none" else text.strip()
    if kind == "Vector":
        components = text.strip().removeprefix("(").removesuffix(")").split(",")
        if len(components) != 4:
            raise ValueError("Enter four comma-separated numbers (R, G, B, A).")
        return tuple(parse_float(component) for component in components)
    return parse_float(text)


def parse_float(text: str) -> float:
    try:
        value = float(text)
    except ValueError:
        raise ValueError("Enter a finite number in the game's float range.") from None
    if not math.isfinite(value) or abs(value) > FLOAT_MAX:
        raise ValueError("Enter a finite number in the game's float range.")
    return value


def format_value(value: Value) -> str:
    if isinstance(value, tuple):
        return ", ".join(format(channel, ".9g") for channel in value)
    return format(value, ".9g") if isinstance(value, float) else value or "None"


@dataclass(frozen=True)
class Parameter:
    name: str
    kind: str
    value: Value
    source: str

    @property
    def key(self) -> ParameterKey:
        return self.kind, self.name.casefold()


@dataclass
class Material:
    path: str
    class_name: str
    parent: str
    parameters: list[Parameter]
    textures: list[str]

    @property
    def editable(self) -> bool:
        return self.class_name == "MaterialInstanceConstant"


def read_material(catalog: Catalog, asset: dict) -> Material:
    """Resolve parameters child-first, stopping at missing parents and cycles."""
    parameters: dict[ParameterKey, Parameter] = {}
    textures: dict[str, str] = {}
    visited: set[str] = set()
    parent = ""
    current = asset
    while current and current["kind"] == "Material" and current["full"].casefold() not in visited:
        name = current["full"]
        visited.add(name.casefold())
        next_parent = ""
        for field, value in json.loads(current["info"]):
            if field == "Parent":
                next_parent = value
            elif field.startswith("Parameter ") and field != "Parameter ":
                parameter = read_parameter(field.removeprefix("Parameter "), str(value), name)
                if parameter is not None:
                    parameters.setdefault(parameter.key, parameter)
        if current is asset:
            parent = next_parent
        for ref in json.loads(current["refs"]):
            row = catalog.find(ref, kind="Texture")
            if row is not None:
                textures.setdefault(ref.casefold(), ref)
        row = catalog.find(next_parent, kind="Material") if next_parent else None
        current = catalog.row(row) if row is not None else None
    return Material(asset["full"], asset["class"], parent, list(parameters.values()), list(textures.values()))


def read_parameter(name: str, text: str, source: str) -> Parameter | None:
    if text.startswith("("):
        try:
            return Parameter(name, "Vector", parse_value("Vector", text), source)
        except ValueError:
            return None
    try:
        return Parameter(name, "Scalar", parse_float(text), source)
    except ValueError:
        if not text or "." in text:
            return Parameter(name, "Texture", text, source)
        return None


def lua_string(text: str) -> str:
    escaped = "".join(
        f"\\{ord(char):03d}" if ord(char) < 32 or ord(char) == 127
        else "\\" + char if char in '"\\' else char
        for char in text
    )
    return f'"{escaped}"'


def export_lua(material: Material, edits: dict[ParameterKey, Value], texture_names: dict[str, str]) -> str:
    """Export a function that applies only changed parameters on the game thread."""
    target = lua_string(f"{material.class_name} {material.path}")
    lines = [
        "-- Call this function on the game thread once the material and textures are loaded.",
        "-- Returns false and the missing object's name if it cannot apply the edits.",
        "return function()",
        f"    local material = mirage.find({target})",
        f"    if not material then return false, {target} end",
    ]
    calls = []
    textures: dict[str, str] = {}
    for parameter in material.parameters:
        if parameter.key not in edits:
            continue
        value = edits[parameter.key]
        name = lua_string(parameter.name)
        argument = repr(value)
        if isinstance(value, tuple):
            argument = "{ " + ", ".join(f"{c} = {v!r}" for c, v in zip("RGBA", value, strict=True)) + " }"
        elif isinstance(value, str):
            argument = "nil"
            if value:
                if value not in textures:
                    var = f"texture_{len(textures) + 1}"
                    textures[value] = var
                    lookup = lua_string(texture_names[value])
                    lines.extend([f"    local {var} = mirage.find({lookup})",
                                  f"    if not {var} then return false, {lookup} end"])
                argument = textures[value]
        calls.append(f'    mirage.call(material, "Set{parameter.kind}ParameterValue", '
                     f'{{ ParameterName = {name}, Value = {argument} }})')
    return "\n".join([*lines, *calls, "    return true", "end", ""])
