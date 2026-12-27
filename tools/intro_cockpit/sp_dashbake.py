# runs inside Painter, STEP and W are put in front by dash.sh: new | bake | maps  -> sp/bake/{N,ACT,ID,POS}.png, sp/dash.spp
import substance_painter.project as p, substance_painter.textureset as t, substance_painter.baking as b, substance_painter.event as ev, substance_painter.export as ex, builtins
from PySide6 import QtCore
if STEP=="new":
    if p.is_open():
        f=p.file_path(); assert f and f.replace("\\","/")==W+"dash.spp", ("another session's project is open", f)
        p.close()
    p.create(W+"dash_low.fbx", settings=p.Settings(default_texture_resolution=2048, normal_map_format=p.NormalMapFormat.DirectX, tangent_space_mode=p.TangentSpace.PerFragment, project_workflow=p.ProjectWorkflow.Default)); print("created")
elif STEP=="bake":
    S=t.all_texture_sets(); assert len(S)==1, [s.name() for s in S]; S=S[0]; S.set_resolution(t.Resolution(4096,2048)); bp=b.BakingParameters.from_texture_set(S); c=bp.common(); U=t.MeshMapUsage; hi=QtCore.QUrl.fromLocalFile(W+"dash_high.fbx").toString(); I=bp.baker(U.ID); A=bp.baker(U.AO)
    q={c["OutputSize"]:(12,11), c["HipolyMesh"]:hi, c["FilterMethod"]:1, c["LowAsHigh"]:False, c["MaxHeight"]:.004, c["MaxDepth"]:.004, c["SubSampling"]:2, c["DilationWidth"]:12, A["MaxDistance"]:.03, bp.baker(U.Curvature)["SamplingRadius"]:.0008}
    q[I["ColorSource"]]=0; b.BakingParameters.set(q)
    bp.set_enabled_bakers([U.Normal,U.ID,U.WorldSpaceNormal,U.AO,U.Curvature,U.Position,U.Thickness]); bp.set_curvature_method(b.CurvatureMethod.FromMesh); builtins._bk=None
    def done(e): builtins._bk=str(e.status)
    builtins._bkcb=done; ev.DISPATCHER.connect_strong(ev.BakingProcessEnded, done); builtins._stop=b.bake_async(S); print("baking")
else:
    S=t.all_texture_sets()[0]; print(builtins._bk); par={"fileFormat":"png","bitDepth":"8","dithering":False,"paddingAlgorithm":"infinite","sizeLog2":[12,11]}
    m=lambda n,s: {"fileName":n,"parameters":par,"channels":[{"destChannel":c,"srcChannel":c,"srcMapType":"meshMap","srcMapName":s} for c in "RGB"]}
    P16=m("POS","position"); P16["parameters"]=dict(par,bitDepth="16"); maps=[m("N","normal_base"),P16,{"fileName":"ACT","parameters":par,"channels":[{"destChannel":d,"srcChannel":"L","srcMapType":"meshMap","srcMapName":x} for d,x in zip("RGB",("ambient_occlusion","curvature","thickness"))]}]
    q=ex.export_project_textures({"exportPath":W+"bake","exportShaderParams":False,"defaultExportPreset":"x","exportPresets":[{"name":"x","maps":maps}],"exportList":[{"rootPath":S.name()}]}); print(q.status,q.message); p.save_as(W+"dash.spp"); print("saved")
