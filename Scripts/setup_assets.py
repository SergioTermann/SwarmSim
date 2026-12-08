# -*- coding: utf-8 -*-
"""一次性生成仿真所需的材质与关卡资产（由 UnrealEditor-Cmd -run=pythonscript 调用）。"""
import unreal

ROOT = "/Game/SwarmSim"
MAT_DIR = ROOT + "/Materials"
MAP_DIR = ROOT + "/Maps"

tools = unreal.AssetToolsHelpers.get_asset_tools()
mel = unreal.MaterialEditingLibrary
eal = unreal.EditorAssetLibrary
MP = unreal.MaterialProperty


def new_material(name):
    path = "%s/%s" % (MAT_DIR, name)
    if eal.does_asset_exist(path):
        eal.delete_asset(path)
    return tools.create_asset(name, MAT_DIR, unreal.Material, unreal.MaterialFactoryNew())


def vparam(mat, name, default, x, y):
    e = mel.create_material_expression(mat, unreal.MaterialExpressionVectorParameter, x, y)
    e.set_editor_property("parameter_name", name)
    e.set_editor_property("default_value", unreal.LinearColor(*default))
    return e


def sparam(mat, name, default, x, y):
    e = mel.create_material_expression(mat, unreal.MaterialExpressionScalarParameter, x, y)
    e.set_editor_property("parameter_name", name)
    e.set_editor_property("default_value", default)
    return e


def binop(mat, cls, a, b, x, y, a_out="", b_out=""):
    e = mel.create_material_expression(mat, cls, x, y)
    mel.connect_material_expressions(a, a_out, e, "A")
    mel.connect_material_expressions(b, b_out, e, "B")
    return e


def finish(mat, ism=True):
    if ism:
        mat.set_editor_property("used_with_instanced_static_meshes", True)
    mel.recompile_material(mat)
    eal.save_loaded_asset(mat)
    unreal.log("SwarmSim: created %s" % mat.get_path_name())


# ---- M_Lit：通用不透明 PBR 材质 ----
m = new_material("M_Lit")
bc = vparam(m, "BaseColor", (0.6, 0.6, 0.6, 1), -500, -200)
me = sparam(m, "Metallic", 0.1, -500, 0)
ro = sparam(m, "Roughness", 0.5, -500, 100)
em = vparam(m, "Emissive", (0, 0, 0, 1), -500, 250)
mel.connect_material_property(bc, "", MP.MP_BASE_COLOR)
mel.connect_material_property(me, "", MP.MP_METALLIC)
mel.connect_material_property(ro, "", MP.MP_ROUGHNESS)
mel.connect_material_property(em, "", MP.MP_EMISSIVE_COLOR)
finish(m)

# ---- M_Emissive：自发光（航灯、信标） ----
m = new_material("M_Emissive")
m.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
c = vparam(m, "Color", (1, 1, 1, 1), -500, 0)
i = sparam(m, "Intensity", 10.0, -500, 200)
mul = binop(m, unreal.MaterialExpressionMultiply, c, i, -250, 0)
mel.connect_material_property(mul, "", MP.MP_EMISSIVE_COLOR)
finish(m)

# ---- M_Holo：半透明全息（雷暴单元、干扰区、传感器视锥） ----
m = new_material("M_Holo")
m.set_editor_property("blend_mode", unreal.BlendMode.BLEND_TRANSLUCENT)
m.set_editor_property("shading_model", unreal.MaterialShadingModel.MSM_UNLIT)
m.set_editor_property("two_sided", True)
c = vparam(m, "Color", (0.2, 0.6, 1.0, 1), -900, -200)
op = sparam(m, "Opacity", 0.25, -900, 200)
edge = sparam(m, "EdgeBoost", 2.0, -900, 0)
base = sparam(m, "BaseGlow", 0.35, -900, 100)
fr = mel.create_material_expression(m, unreal.MaterialExpressionFresnel, -900, 350)
fr.set_editor_property("exponent", 2.5)
fr.set_editor_property("base_reflect_fraction", 0.04)
fe = binop(m, unreal.MaterialExpressionMultiply, fr, edge, -650, 50)
fa = binop(m, unreal.MaterialExpressionAdd, fe, base, -450, 50)
emis = binop(m, unreal.MaterialExpressionMultiply, c, fa, -250, -100)
mel.connect_material_property(emis, "", MP.MP_EMISSIVE_COLOR)
fo = mel.create_material_expression(m, unreal.MaterialExpressionAdd, -650, 300)
mel.connect_material_expressions(fr, "", fo, "A")
fo.set_editor_property("const_b", 0.35)
opm = binop(m, unreal.MaterialExpressionMultiply, op, fo, -450, 300)
sat = mel.create_material_expression(m, unreal.MaterialExpressionSaturate, -250, 300)
mel.connect_material_expressions(opm, "", sat, "")
mel.connect_material_property(sat, "", MP.MP_OPACITY)
finish(m)

# ---- M_Terrain：顶点色地形 ----
m = new_material("M_Terrain")
vc = mel.create_material_expression(m, unreal.MaterialExpressionVertexColor, -600, 0)
noise = mel.create_material_expression(m, unreal.MaterialExpressionNoise, -900, 250)
noise.set_editor_property("scale", 0.02)
noise.set_editor_property("levels", 4)
noise.set_editor_property("output_min", 0.82)
noise.set_editor_property("output_max", 1.12)
mul = binop(m, unreal.MaterialExpressionMultiply, vc, noise, -350, 0)
mel.connect_material_property(mul, "", MP.MP_BASE_COLOR)
r = mel.create_material_expression(m, unreal.MaterialExpressionConstant, -350, 200)
r.set_editor_property("r", 0.88)
mel.connect_material_property(r, "", MP.MP_ROUGHNESS)
s = mel.create_material_expression(m, unreal.MaterialExpressionConstant, -350, 300)
s.set_editor_property("r", 0.25)
mel.connect_material_property(s, "", MP.MP_SPECULAR)
finish(m, ism=False)

# ---- 关卡：空关卡，所有内容由 C++ GameMode 运行时生成 ----
map_path = MAP_DIR + "/SwarmArena"
if not eal.does_asset_exist(map_path):
    world = tools.create_asset("SwarmArena", MAP_DIR, unreal.World, unreal.WorldFactory())
    eal.save_loaded_asset(world)
    unreal.log("SwarmSim: created map %s" % map_path)

unreal.log("SwarmSim: asset setup finished")
