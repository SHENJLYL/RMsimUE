"""Author bounded, renderer-only animation on the imported display finishes."""
import unreal

asset_dir = "/Game/RMSim/Maps/rmuc2027/Dart/UserAssets"
source = asset_dir + "/UserDart_dart_launcher_guanghui_15"
destination = asset_dir + "/Presentation/UserDart_CoilDisplay"
assets = unreal.EditorAssetLibrary
edit = unreal.MaterialEditingLibrary

if assets.does_asset_exist(destination):
    material = unreal.load_asset(destination)
else:
    assets.make_directory(asset_dir + "/Presentation")
    material = assets.duplicate_asset(source, destination)
if not isinstance(material, unreal.Material):
    raise RuntimeError("The imported coil finish must be an editable Material.")

def node(cls, x, y, **properties):
    result = edit.create_material_expression(material, cls, x, y)
    if not result:
        raise RuntimeError(f"Could not create {cls}")
    for key, value in properties.items():
        result.set_editor_property(key, value)
    return result

def bind(sender, receiver, pin):
    if not edit.connect_material_expressions(sender, "", receiver, pin):
        raise RuntimeError(f"Could not connect {receiver.get_class().get_name()}.{pin}")

property = unreal.MaterialProperty.MP_WORLD_POSITION_OFFSET
if not edit.get_material_property_input_node(material, property):
    # A bounded cosmetic warp about the rendered object's centre. This graph
    # changes visible vertices only and does not model a mechanical joint.
    world = node(unreal.MaterialExpressionWorldPosition, -1100, 520)
    origin = node(unreal.MaterialExpressionObjectPositionWS, -1100, 660)
    relative = node(unreal.MaterialExpressionSubtract, -860, 540)
    bind(world, relative, "A")
    bind(origin, relative, "B")

    axis = node(unreal.MaterialExpressionConstant3Vector, -1100, 830,
                constant=unreal.LinearColor(.8944272, 0., .4472136, 0.))
    axis_world = node(unreal.MaterialExpressionTransform, -860, 810,
                      transform_source_type=unreal.MaterialVectorCoordTransformSource.TRANSFORMSOURCE_LOCAL,
                      transform_type=unreal.MaterialVectorCoordTransform.TRANSFORM_WORLD)
    bind(axis, axis_world, "")
    projection = node(unreal.MaterialExpressionDotProduct, -600, 565)
    bind(relative, projection, "A")
    bind(axis_world, projection, "B")

    strength = node(unreal.MaterialExpressionScalarParameter, -850, 1030,
                    parameter_name="DartCoilDisplayMotion", default_value=0.)
    factor = node(unreal.MaterialExpressionMultiply, -610, 930, const_b=-.18)
    bind(strength, factor, "A")
    displaced = node(unreal.MaterialExpressionMultiply, -375, 600)
    bind(projection, displaced, "A")
    bind(factor, displaced, "B")
    limit = node(unreal.MaterialExpressionClamp, -170, 600, min_default=-6., max_default=6.)
    bind(displaced, limit, "")

    offset = node(unreal.MaterialExpressionMultiply, 50, 580)
    bind(axis_world, offset, "A")
    bind(limit, offset, "B")
    if not edit.connect_material_property(offset, "", property):
        raise RuntimeError("Could not connect the cosmetic coil warp.")

edit.recompile_material(material)
if not assets.save_loaded_asset(material):
    raise RuntimeError(f"Could not save {destination}")
unreal.log(f"RMUC_DART_COIL_DISPLAY_READY {destination}")


def author_display_warp(slot, name, parameter, shader):
    global material
    path = f"{asset_dir}/Presentation/{name}"
    material = unreal.load_asset(path) if assets.does_asset_exist(path) else assets.duplicate_asset(
        f"{asset_dir}/UserDart_dart_launcher_guanghui_{slot}", path)
    if not isinstance(material, unreal.Material):
        raise RuntimeError(f"Missing imported display finish {slot}")
    warp = edit.get_material_property_input_node(material, property)
    if not warp:
        local = node(unreal.MaterialExpressionPreSkinnedPosition, -980, 510)
        bounds = node(unreal.MaterialExpressionObjectLocalBounds, -980, 650)
        amount = node(unreal.MaterialExpressionScalarParameter, -980, 820,
                      parameter_name=parameter, default_value=0.)
        inputs = []
        for pin in ("Local", "BoundsMin", "Extents", "Amount"):
            custom_input = unreal.CustomInput()
            custom_input.set_editor_property("input_name", pin)
            inputs.append(custom_input)
        warp = node(
            unreal.MaterialExpressionCustom, -675, 600,
            code=shader, output_type=unreal.CustomMaterialOutputType.CMOT_FLOAT3,
            inputs=inputs,
        )
        for source_node, output, pin in (
            (local, "", "Local"), (bounds, "Min", "BoundsMin"),
            (bounds, "Extents", "Extents"), (amount, "", "Amount")
        ):
            if not edit.connect_material_expressions(source_node, output, warp, pin):
                raise RuntimeError(f"Could not connect {name}.{pin}")
        transform = node(unreal.MaterialExpressionTransform, -375, 600,
                         transform_source_type=unreal.MaterialVectorCoordTransformSource.TRANSFORMSOURCE_LOCAL,
                         transform_type=unreal.MaterialVectorCoordTransform.TRANSFORM_WORLD)
        bind(warp, transform, "")
        if not edit.connect_material_property(transform, "", property):
            raise RuntimeError(f"Could not connect offset for {name}")
    edit.recompile_material(material)
    if not assets.save_loaded_asset(material):
        raise RuntimeError(f"Could not save {path}")
    unreal.log(f"RMUC_DART_DISPLAY_FINISH_READY {path}")


# Artwork masks use broad fractions of the render bounds. Their offsets do not
# represent a joint, an attachment, or a change to the imported asset.
author_display_warp("00", "UserDart_DarkCoilDisplay", "DartCoilDisplayMotion", """
    float3 p = (Local - BoundsMin) / max(Extents, 1.0);
    float side = abs(p.y - .5);
    float rail = smoothstep(.59, .65, p.x) * (1 - smoothstep(.85, .92, p.x));
    float rows = smoothstep(.045, .08, side) * (1 - smoothstep(.15, .195, side));
    float rising = 1 - smoothstep(.035, .065, abs(p.z - (.77 * p.x + .25)));
    float step = clamp((p.x - .64) * 26., 0., 4.5);
    return float3(1., 0., .52) * (rail * rows * rising * step * Amount);
""")

author_display_warp("03", "UserDart_LatchDisplay", "DartLatchDisplayMotion", """
    float3 p = (Local - BoundsMin) / max(Extents, 1.0);
    float patch = smoothstep(.51, .555, p.x) * (1 - smoothstep(.635, .69, p.x));
    patch *= smoothstep(.59, .63, p.z) * (1 - smoothstep(.82, .87, p.z));
    float lift = clamp((p.x - .53) * 45., 0., 4.5);
    return float3(.35, 0., -1.) * (patch * lift * Amount);
""")
