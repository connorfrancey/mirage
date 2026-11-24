import json
from contextlib import closing

import pytest
from mirage_tools.asset_browser.catalog import Catalog, load_catalog
from mirage_tools.asset_browser.material import (
    Material,
    Parameter,
    export_lua,
    parse_value,
    read_material,
)


def test_material_inheritance_uses_nearest_override_and_stops_at_cycles(tmp_path):
    def asset(path, kind, cls, info, refs):
        return {
            "kind": kind, "full": path, "package": "Pkg", "path": path.removeprefix("Pkg."),
            "class": cls, "bytes": 0, "summary": "", "info": info, "refs": refs,
        }

    records = [
        asset("Pkg.Child", "Material", "MaterialInstanceConstant",
              [["Parent", "Pkg.Parent"], ["Parameter Tint", "(1, 0, 0, 1)"]],
              ["Pkg.Parent"]),
        asset("Pkg.Parent", "Material", "MaterialInstanceConstant",
              [["Parent", "Pkg.Child"], ["Parameter tint", "(0, 1, 0, 1)"], ["Parameter Roughness", "0.25"]],
              ["Pkg.Child", "Pkg.Albedo"]),
        asset("Pkg.Albedo", "Texture", "Texture2D", [], []),
    ]
    source = tmp_path / "assets.jsonl"
    source.write_text("\n".join(map(json.dumps, records)), encoding="utf-8")
    database = tmp_path / "assets.sqlite"
    load_catalog(source, database)
    with closing(Catalog(database)) as catalog:
        result = read_material(catalog, catalog.row(catalog.find("Pkg.Child")))

    assert result.parent == "Pkg.Parent"
    assert result.textures == ["Pkg.Albedo"]
    assert [(p.name, p.value, p.source) for p in result.parameters] == [
        ("Tint", (1.0, 0.0, 0.0, 1.0), "Pkg.Child"),
        ("Roughness", 0.25, "Pkg.Parent"),
    ]


@pytest.mark.parametrize(("kind", "value"), [("Scalar", "nan"), ("Scalar", "1e40"), ("Vector", "(1, 0, 0)")])
def test_invalid_material_parameter_values(kind, value):
    with pytest.raises(ValueError):
        parse_value(kind, value)


def test_lua_export_resolves_textures_before_setting_only_edited_parameters():
    parameters = [
        Parameter("Tint", "Vector", (1.0, 1.0, 1.0, 1.0), "Pkg.Child"),
        Parameter("Roughness", "Scalar", 0.25, "Pkg.Parent"),
        Parameter("Diffuse", "Texture", "Pkg.Before", "Pkg.Parent"),
    ]
    material = Material("Pkg.Child", "MaterialInstanceConstant", "Pkg.Parent", parameters, [])
    lua = export_lua(material, {
        ("Vector", "tint"): (0.0, 0.5, 1.0, 1.0),
        ("Texture", "diffuse"): "Pkg.After",
    }, {"Pkg.After": "Texture2D Pkg.After"})
    assert 'mirage.find("MaterialInstanceConstant Pkg.Child")' in lua
    assert lua.index('mirage.find("Texture2D Pkg.After")') < lua.index("mirage.call")
    assert 'ParameterName = "Tint", Value = { R = 0.0, G = 0.5, B = 1.0, A = 1.0 }' in lua
    assert 'ParameterName = "Diffuse", Value = texture_1' in lua
    assert "Roughness" not in lua
