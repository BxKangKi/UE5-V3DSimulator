# Copyright © 2026 BxKangKi. Licensed under the MIT License.
# Unreal Engine 5.8 Editor Python Console script:
#   1) Creates / rebuilds unified master VFX material: /V3DRuntime/VFX/M_V3D_VFX
#      (Custom node includes /V3D/v3d_vfx.ush -> V3D_EvaluateVFXShape)
#   2) Rebuilds unified master Niagara system:         /V3DRuntime/VFX/NS_V3D_VFX
#      by scanning /Niagara via AssetRegistry and duplicating a real built-in
#      Sprite System template (RadialBurst / SimpleExplosion / Fountain) so it
#      always includes a working Sprite Emitter.
#   3) Assigns both to UV3DSimulatorAssetRegistry.EffectDefaults and saves.
#
# Usage in Unreal Editor Python Console:
#   exec(open(r"<PathToProject>/Scripts/setup_v3d_vfx.py", encoding="utf-8").read())

import unreal

VFX_PACKAGE_PATH = "/V3DRuntime/VFX"
MAT_NAME = "M_V3D_VFX"
MAT_ASSET_PATH = f"{VFX_PACKAGE_PATH}/{MAT_NAME}"
NS_NAME = "NS_V3D_VFX"
NS_ASSET_PATH = f"{VFX_PACKAGE_PATH}/{NS_NAME}"
VFX_USH_PATH = "/V3D/v3d_vfx.ush"

# Set True to replace an existing empty NS_V3D_VFX with a real template system
FORCE_REBUILD_NIAGARA = True


def _ensure_directory(path: str) -> None:
    if not unreal.EditorAssetLibrary.does_directory_exist(path):
        unreal.EditorAssetLibrary.make_directory(path)


def _make_scalar(mel, mat, name: str, default_value: float, x: int, y: int):
    node = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, x, y)
    node.set_editor_property("parameter_name", name)
    node.set_editor_property("default_value", float(default_value))
    node.set_editor_property("group", "V3D_VFX")
    return node


def _make_vector(mel, mat, name: str, rgba, x: int, y: int):
    node = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, x, y)
    node.set_editor_property("parameter_name", name)
    node.set_editor_property("default_value", unreal.LinearColor(*rgba))
    node.set_editor_property("group", "V3D_VFX")
    return node


def build_master_vfx_material():
    _ensure_directory(VFX_PACKAGE_PATH)
    mel = unreal.MaterialEditingLibrary

    if unreal.EditorAssetLibrary.does_asset_exist(MAT_ASSET_PATH):
        mat = unreal.EditorAssetLibrary.load_asset(MAT_ASSET_PATH)
        mel.delete_all_material_expressions(mat)
    else:
        asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
        mat = asset_tools.create_asset(MAT_NAME, VFX_PACKAGE_PATH, unreal.Material, unreal.MaterialFactoryNew())

    if mat is None:
        raise RuntimeError(f"Failed to create or load {MAT_ASSET_PATH}")

    mat.set_editor_property("blend_mode", unreal.BlendMode.BLEND_TRANSLUCENT)
    mat.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
    mat.set_editor_property("two_sided", True)
    mat.set_editor_property("used_with_niagara_sprites", True)
    mat.set_editor_property("used_with_niagara_ribbons", True)
    mat.set_editor_property("used_with_niagara_mesh_particles", True)

    p_tint = _make_vector(mel, mat, "TintColor", (1.0, 1.0, 1.0, 1.0), -1100, -420)
    p_emissive = _make_scalar(mel, mat, "EmissiveIntensity", 1.5, -500, -460)
    p_opacity = _make_scalar(mel, mat, "Opacity", 1.0, -500, 320)
    p_softness = _make_scalar(mel, mat, "Softness", 2.0, -1100, 340)
    p_shape = _make_scalar(mel, mat, "ShapeMode", 0.0, -1100, 240)
    p_use_tex = _make_scalar(mel, mat, "UseTexture", 0.0, -780, -80)
    p_depth_fade = _make_scalar(mel, mat, "DepthFadeDistance", 24.0, -260, 420)
    p_uv_scale_u = _make_scalar(mel, mat, "UVScaleU", 1.0, -1650, -120)
    p_uv_scale_v = _make_scalar(mel, mat, "UVScaleV", 1.0, -1650, -20)
    p_scroll_u = _make_scalar(mel, mat, "ScrollSpeedU", 0.0, -1650, 120)
    p_scroll_v = _make_scalar(mel, mat, "ScrollSpeedV", 0.0, -1650, 220)

    # UV transform: TexCoord * (UVScaleU, UVScaleV) + Time * (ScrollSpeedU, ScrollSpeedV)
    uv_node = mel.create_material_expression(mat, unreal.MaterialExpressionTextureCoordinate, -1650, -240)
    uv_scale_vec = mel.create_material_expression(mat, unreal.MaterialExpressionAppendVector, -1440, -80)
    mel.connect_material_expressions(p_uv_scale_u, "", uv_scale_vec, "A")
    mel.connect_material_expressions(p_uv_scale_v, "", uv_scale_vec, "B")

    uv_scaled = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -1280, -180)
    mel.connect_material_expressions(uv_node, "", uv_scaled, "A")
    mel.connect_material_expressions(uv_scale_vec, "", uv_scaled, "B")

    time_node = mel.create_material_expression(mat, unreal.MaterialExpressionTime, -1440, 60)
    scroll_vec = mel.create_material_expression(mat, unreal.MaterialExpressionAppendVector, -1440, 160)
    mel.connect_material_expressions(p_scroll_u, "", scroll_vec, "A")
    mel.connect_material_expressions(p_scroll_v, "", scroll_vec, "B")

    uv_offset = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -1280, 100)
    mel.connect_material_expressions(time_node, "", uv_offset, "A")
    mel.connect_material_expressions(scroll_vec, "", uv_offset, "B")

    uv_final = mel.create_material_expression(mat, unreal.MaterialExpressionAdd, -1100, -40)
    mel.connect_material_expressions(uv_scaled, "", uv_final, "A")
    mel.connect_material_expressions(uv_offset, "", uv_final, "B")

    tex_param = mel.create_material_expression(mat, unreal.MaterialExpressionTextureSampleParameter2D, -900, -240)
    tex_param.set_editor_property("parameter_name", "BaseTexture")
    tex_param.set_editor_property("group", "V3D_VFX")
    white_tex = unreal.EditorAssetLibrary.load_asset("/Engine/EngineResources/WhiteSquareTexture")
    if white_tex is not None:
        tex_param.set_editor_property("texture", white_tex)
    mel.connect_material_expressions(uv_final, "", tex_param, "UVs")

    # Procedural ShapeMode Custom node backed by /V3D/v3d_vfx.ush
    custom_shape = mel.create_material_expression(mat, unreal.MaterialExpressionCustom, -820, 220)
    custom_shape.set_editor_property("description", "V3D Procedural VFX Shape (/V3D/v3d_vfx.ush)")
    custom_shape.set_editor_property("output_type", unreal.CustomMaterialOutputType.CMOT_FLOAT1)
    custom_shape.set_editor_property("include_file_paths", [VFX_USH_PATH])
    custom_shape.set_editor_property("code", "return V3D_EvaluateVFXShape(UV, ShapeMode, Softness);")

    in_uv = unreal.CustomInput()
    in_uv.set_editor_property("input_name", "UV")
    in_shape = unreal.CustomInput()
    in_shape.set_editor_property("input_name", "ShapeMode")
    in_soft = unreal.CustomInput()
    in_soft.set_editor_property("input_name", "Softness")
    custom_shape.set_editor_property("inputs", [in_uv, in_shape, in_soft])

    mel.connect_material_expressions(uv_final, "", custom_shape, "UV")
    mel.connect_material_expressions(p_shape, "", custom_shape, "ShapeMode")
    mel.connect_material_expressions(p_softness, "", custom_shape, "Softness")

    p_color = mel.create_material_expression(mat, unreal.MaterialExpressionParticleColor, -900, -540)
    const_white = mel.create_material_expression(mat, unreal.MaterialExpressionConstant3Vector, -780, -340)
    const_white.set_editor_property("constant", unreal.LinearColor(1.0, 1.0, 1.0, 1.0))

    tex_rgb_lerp = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -600, -260)
    mel.connect_material_expressions(const_white, "", tex_rgb_lerp, "A")
    mel.connect_material_expressions(tex_param, "", tex_rgb_lerp, "B")
    mel.connect_material_expressions(p_use_tex, "", tex_rgb_lerp, "Alpha")

    color_mul1 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -600, -440)
    mel.connect_material_expressions(p_color, "", color_mul1, "A")
    mel.connect_material_expressions(p_tint, "", color_mul1, "B")

    color_mul2 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -420, -340)
    mel.connect_material_expressions(color_mul1, "", color_mul2, "A")
    mel.connect_material_expressions(tex_rgb_lerp, "", color_mul2, "B")

    emissive_mul = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -220, -360)
    mel.connect_material_expressions(color_mul2, "", emissive_mul, "A")
    mel.connect_material_expressions(p_emissive, "", emissive_mul, "B")
    mel.connect_material_property(emissive_mul, "", unreal.MaterialProperty.MP_EMISSIVE_COLOR)

    mask_lerp = mel.create_material_expression(mat, unreal.MaterialExpressionLinearInterpolate, -580, 140)
    mel.connect_material_expressions(custom_shape, "", mask_lerp, "A")
    mel.connect_material_expressions(tex_param, "A", mask_lerp, "B")
    mel.connect_material_expressions(p_use_tex, "", mask_lerp, "Alpha")

    alpha_mul1 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -580, 20)
    mel.connect_material_expressions(p_color, "A", alpha_mul1, "A")
    mel.connect_material_expressions(p_tint, "A", alpha_mul1, "B")

    alpha_mul2 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -400, 100)
    mel.connect_material_expressions(alpha_mul1, "", alpha_mul2, "A")
    mel.connect_material_expressions(mask_lerp, "", alpha_mul2, "B")

    alpha_mul3 = mel.create_material_expression(mat, unreal.MaterialExpressionMultiply, -260, 180)
    mel.connect_material_expressions(alpha_mul2, "", alpha_mul3, "A")
    mel.connect_material_expressions(p_opacity, "", alpha_mul3, "B")

    alpha_sat = mel.create_material_expression(mat, unreal.MaterialExpressionSaturate, -140, 200)
    mel.connect_material_expressions(alpha_mul3, "", alpha_sat, "")

    depth_fade = mel.create_material_expression(mat, unreal.MaterialExpressionDepthFade, -20, 260)
    mel.connect_material_expressions(alpha_sat, "", depth_fade, "Opacity")
    mel.connect_material_expressions(p_depth_fade, "", depth_fade, "FadeDistance")
    mel.connect_material_property(depth_fade, "", unreal.MaterialProperty.MP_OPACITY)

    mel.layout_material_expressions(mat)
    mel.recompile_material(mat)
    unreal.EditorAssetLibrary.save_loaded_asset(mat)
    unreal.log(f"[V3D VFX] Built and saved master material: {MAT_ASSET_PATH} (using {VFX_USH_PATH})")
    return mat


def _find_builtin_niagara_system_template():
    """Scans /Niagara plugin content via AssetRegistry and picks a built-in Sprite System template."""
    ar = unreal.AssetRegistryHelpers.get_asset_registry()
    ar.scan_paths_synchronous(["/Niagara"], True)

    class_path = unreal.TopLevelAssetPath("/Script/Niagara", "NiagaraSystem")
    all_systems = ar.get_assets_by_class(class_path, True) or []

    preferred_names = [
        "GPUParticles",
        "RadialBurst",
        "SimpleExplosion",
        "Fountain",
        "OmnidirectionalBurst",
        "Minimal",
        "SimpleSpriteBurst",
    ]
    niagara_templates = []
    for ad in all_systems:
        pkg = str(ad.package_name)
        if pkg.startswith("/Niagara/") and "Templates" in pkg:
            niagara_templates.append((str(ad.asset_name), pkg))

    for pref in preferred_names:
        for name, pkg in niagara_templates:
            if name.lower() == pref.lower():
                return pkg

    if niagara_templates:
        return niagara_templates[0][1]

    for ad in all_systems:
        pkg = str(ad.package_name)
        if pkg.startswith("/Niagara/"):
            return pkg
    return None


def ensure_master_niagara_system():
    _ensure_directory(VFX_PACKAGE_PATH)

    if unreal.EditorAssetLibrary.does_asset_exist(NS_ASSET_PATH):
        if FORCE_REBUILD_NIAGARA:
            old_ns = unreal.EditorAssetLibrary.load_asset(NS_ASSET_PATH)
            if old_ns is not None:
                editor_sub = unreal.get_editor_subsystem(unreal.AssetEditorSubsystem)
                if editor_sub is not None:
                    editor_sub.close_all_editors_for_asset(old_ns)
            unreal.EditorAssetLibrary.delete_asset(NS_ASSET_PATH)
            unreal.log(f"[V3D VFX] Removed previous {NS_ASSET_PATH} for clean template rebuild.")
        else:
            ns = unreal.EditorAssetLibrary.load_asset(NS_ASSET_PATH)
            unreal.log(f"[V3D VFX] Loaded existing master Niagara system: {NS_ASSET_PATH}")
            return ns

    template_pkg = _find_builtin_niagara_system_template()
    ns = None
    if template_pkg:
        unreal.log(f"[V3D VFX] Duplicating Niagara System template: {template_pkg} -> {NS_ASSET_PATH}")
        if unreal.EditorAssetLibrary.duplicate_asset(template_pkg, NS_ASSET_PATH):
            ns = unreal.EditorAssetLibrary.load_asset(NS_ASSET_PATH)
    else:
        unreal.log_warning("[V3D VFX] No built-in /Niagara System templates found in AssetRegistry.")

    if ns is None:
        factory_cls = getattr(unreal, "NiagaraSystemFactoryNew", None)
        ns_cls = getattr(unreal, "NiagaraSystem", None)
        if factory_cls is not None and ns_cls is not None:
            asset_tools = unreal.AssetToolsHelpers.get_asset_tools()
            ns = asset_tools.create_asset(NS_NAME, VFX_PACKAGE_PATH, ns_cls, factory_cls())

    if ns is not None:
        # Enable default System Fixed Bounds for GPUCompute Sim (runtime UV3DEffectSubsystem adjusts bounds per spawn)
        try:
            bounds = unreal.Box(unreal.Vector(-500.0, -500.0, -500.0), unreal.Vector(500.0, 500.0, 500.0))
            ns.set_editor_property("fixed_bounds", bounds)
        except Exception:
            pass
        unreal.EditorAssetLibrary.save_loaded_asset(ns)
        unreal.log(f"[V3D VFX] Saved master Niagara system with GPU-ready fixed bounds: {NS_ASSET_PATH}")
    return ns


def assign_to_asset_registry(mat, ns):
    ar = unreal.AssetRegistryHelpers.get_asset_registry()
    class_path = unreal.TopLevelAssetPath("/Script/V3DSimulator", "V3DSimulatorAssetRegistry")
    assets = ar.get_assets_by_class(class_path, True) or []

    if not assets:
        unreal.log_warning("[V3D VFX] No UV3DSimulatorAssetRegistry DataAsset found in /Game.")
        return

    for asset_data in assets:
        reg = asset_data.get_asset()
        if reg is None:
            continue
        try:
            defaults = reg.get_editor_property("effect_defaults")
            if mat is not None:
                defaults.set_editor_property("vfx_material", mat)
            if ns is not None:
                defaults.set_editor_property("vfx_system", ns)
            reg.set_editor_property("effect_defaults", defaults)
            unreal.EditorAssetLibrary.save_loaded_asset(reg)
            unreal.log(f"[V3D VFX] Updated AssetRegistry: {asset_data.package_name}")
        except Exception as exc:
            unreal.log_warning(f"[V3D VFX] Failed to update {asset_data.package_name}: {exc}")


def run():
    mat = build_master_vfx_material()
    ns = ensure_master_niagara_system()
    assign_to_asset_registry(mat, ns)

    if ns is not None:
        try:
            editor_sub = unreal.get_editor_subsystem(unreal.AssetEditorSubsystem)
            if editor_sub is not None:
                editor_sub.open_editor_for_assets([ns])
        except Exception as exc:
            unreal.log_warning(f"[V3D VFX] Could not open Niagara editor automatically: {exc}")

    unreal.log(
        "[V3D VFX] Complete!\n"
        f"  Material: {MAT_ASSET_PATH} (Custom node -> {VFX_USH_PATH})\n"
        f"  Niagara:  {NS_ASSET_PATH}\n"
        "In the opened NS_V3D_VFX editor, bind these User Parameters once and Save:\n"
        "  [User Parameters Panel (+)]\n"
        f"    - User.VFXMaterial    (Material Interface) -> default: {MAT_ASSET_PATH}\n"
        "    - User.SpawnCount     (int32)   -> Emitter Update > Spawn Burst Instantaneous > Spawn Count\n"
        "    - User.SpawnRate      (float)   -> Emitter Update > Spawn Rate > Spawn Rate\n"
        "    - User.SpawnRadius    (float)   -> Particle Spawn > Shape Location > Sphere Radius\n"
        "    - User.Lifetime       (float)   -> Particle Spawn > Initialize Particle > Lifetime\n"
        "    - User.SpriteSize     (float)   -> Particle Spawn > Initialize Particle > Uniform Sprite Size\n"
        "    - User.EndSpriteSize  (float)   -> Particle Update > Scale Sprite Size\n"
        "    - User.Color          (LinearColor) -> Particle Spawn > Initialize Particle > Color\n"
        "    - User.ColorEnd       (LinearColor) -> Particle Update > Scale Color\n"
        "    - User.Velocity       (Vector)  -> Particle Spawn > Add Velocity\n"
        "    - User.Speed          (float)   -> Particle Spawn > Add Velocity in Cone / Speed\n"
        "    - User.SpreadAngle    (float)   -> Particle Spawn > Add Velocity in Cone > Cone Angle\n"
        "    - User.Gravity        (float)   -> Particle Update > Gravity Force (Z)\n"
        "    - User.Drag           (float)   -> Particle Update > Drag\n"
        "    - User.RotationRate   (float)   -> Particle Update > Sprite Rotation Rate\n"
        "  [Emitter Properties (GPU Simulation)]\n"
        "    - Sim Target = GPUCompute Sim\n"
        "    - Calculate Bounds Mode = Fixed (Min: -500,-500,-500 / Max: 500,500,500; runtime auto-adjusts via SetSystemFixedBounds)\n"
        "  [Sprite Renderer]\n"
        f"    - Material = {MAT_ASSET_PATH}\n"
        "    - MaterialUserParamBinding = User.VFXMaterial"
    )


if __name__ == "__main__":
    run()
