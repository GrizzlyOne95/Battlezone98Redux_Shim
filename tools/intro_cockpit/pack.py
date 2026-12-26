"""pack.py [mesh|tex] : game/ -> the files OpenShim ships (mesh, DXT1 textures, material and programs)"""
import sys, os, numpy as np; from concurrent.futures import ThreadPoolExecutor
H = os.path.dirname(os.path.abspath(__file__)); G = os.path.join(H, "..", "..", "..")      # the two toolkits are looked for beside this repository
KIT = os.environ.get("BZ98R_BLENDER_TOOLKIT") or os.path.join(G, "BZ98RBlenderToolKit"); BOX = os.environ.get("BZ98_MODDING_TOOLBOX") or os.path.join(G, "Battlezone98_Modding_Toolbox"); sys.path[:0] = [os.path.join(KIT, "bz98tools", "ogretools"), BOX]; A = sys.argv[1:] or ["mesh", "tex"]
if "mesh" in A: import ogre_xml_codec; ogre_xml_codec.convert_file("game/osh_film_dash.mesh.xml", "game/osh_film_dash.mesh", quiet=True); print("mesh", os.path.getsize("game/osh_film_dash.mesh"))
if "tex" in A:
    from bztoolbox.modules.textures import bcpack; from PIL import Image
    def one(j):
        s, d, size = j; a = np.asarray(Image.open(s).convert("RGBA").resize(size, 3)); w, h = size; k = "DXT5" if d.endswith("_n.dds") else "DXT1"; bcpack.write_dds(d, w, h, [bcpack.encode_level(v, k) for v in bcpack.build_chain([a], w, h)[0]], k); return d, os.path.getsize(d)
    with ThreadPoolExecutor(3) as X: print(*X.map(one, [("tex/dash_d.png", "game/osh_film_dash_d.dds", (4096, 2048)), ("tex/dash_e.png", "game/osh_film_dash_e.dds", (2048, 1024)), ("tex/dash_ng.png", "game/osh_film_dash_n.dds", (2048, 1024)), ("tex/osh_film_glyphs.png", "game/osh_film_glyphs.dds", (512, 128))]))
SM = {"SM4": ("ps_4_0", "vs_4_0", ""), "SM3": ("ps_3_0", "vs_3_0", "SM3=1")}; o = ["// The 1998 intro film's cockpit dash (intro_cockpit.cpp). Written by tools/intro_cockpit/pack.py"]
for s, (ps, vs, d) in SM.items():
    pre = f"\tpreprocessor_defines {d}\n" if d else ""
    o.append(f"""vertex_program osh_film_dash_vs_{s} hlsl
{{
	source osh_film_dash.hlsl
	entry_point dash_vs
	target {vs}
{pre}	default_params
	{{
		param_named_auto projMat projection_matrix
		param_named dashRoll float4 0 0 0 1
		param_named dashView float4 0 0 0 0
	}}
}}
fragment_program osh_film_dash_ps_{s} hlsl
{{
	source osh_film_dash.hlsl
	entry_point dash_ps
	target {ps}
{pre}	default_params
	{{
		param_named_auto ambient ambient_light_colour
		param_named_auto sun light_diffuse_colour 0
		param_named_auto sunDir light_direction_view_space 0
		param_named_auto time time_0_x 60
		param_named lights float4 2.4 .55 1.3 3
		param_named dashState float4 1 1 0 0
		param_named dashRoll float4 0 0 0 1
		param_named dashView float4 0 0 0 0
		param_named dashLight float4 1 0 0 0
		param_named glow float 0
	}}
}}""")
open("game/osh_film_dash.program", "w", newline="\n").write("\n".join(o) + "\n")
q = [f"{a}{b}" for a in ("high", "medium", "low", "lowest") for b in ("-pssm", "", "-noshadow")] + ["glow"]; m = ["// The 1998 intro film's cockpit dash. Written by tools/intro_cockpit/pack.py", "material osh_film_dash", "{", "\treceive_shadows off"]
for s in SM:
    for k in q:
        t = "".join(f"\t\t\ttexture_unit\n\t\t\t{{\n\t\t\t\ttexture osh_film_{n}.dds\n\t\t\t\ttex_address_mode clamp\n\t\t\t\tfiltering anisotropic\n\t\t\t\tmax_anisotropy 8\n\t\t\t}}\n" for n in ("dash_d", "dash_e", "glyphs", "dash_n"))
        m.append(f"\ttechnique\n\t{{\n\t\tscheme {k}\n\t\tpass\n\t\t{{\n\t\t\tlighting off\n\t\t\tvertex_program_ref osh_film_dash_vs_{s}\n\t\t\t{{\n\t\t\t}}\n\t\t\tfragment_program_ref osh_film_dash_ps_{s}\n\t\t\t{{\n" + ("\t\t\t\tparam_named glow float 1\n" if k == "glow" else "") + f"\t\t\t}}\n{t}\t\t}}\n\t}}")
open("game/osh_film_dash.material", "w", newline="\n").write("\n".join(m) + "\n}\n"); print(sorted(os.listdir("game")))
