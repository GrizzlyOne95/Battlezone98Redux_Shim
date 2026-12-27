# STEP and W are put in front by dash.sh. Runs inside Painter with sp/dash.spp open: rebuilds the layers from sp/m_*.png, exports sp/ex/{BASE,ORM}.png, saves
import substance_painter.project as p, substance_painter.textureset as t, substance_painter.layerstack as ls, substance_painter.export as ex, substance_painter.resource as r, substance_painter.colormanagement as cm
assert p.is_open() and (p.file_path() or "").replace("\\","/")==W+"dash.spp", p.file_path()
S=t.all_texture_sets()[0]; k=S.all_stacks()[0]; C=t.ChannelType; I=ls.InsertPosition
for n in ls.get_root_layer_nodes(k): ls.delete_node(n)
SM={x.identifier().name:x.identifier() for x in r.search("") if "SMART_MASK" in str(x.type())}
T={}
def tex(n):
    if n not in T: T[n]=r.import_project_resource(W+"m_"+n+".png", r.Usage.TEXTURE).identifier()
    return T[n]
rgb=lambda c: cm.Color(*[v/255 for v in c]); g=lambda v: cm.Color(v,v,v); top=lambda: I.from_textureset_stack(k)
def fill(nm, pos, base=None, rough=None, metal=None, mask=None, smart=None, op=1.):
    n=ls.insert_fill(pos); n.set_name(nm); V={C.BaseColor:base and rgb(base), C.Roughness:None if rough is None else g(rough), C.Metallic:None if metal is None else g(metal)}; V={a:b for a,b in V.items() if b}; n.active_channels=set(V)
    for a,b in V.items(): n.set_source(a,b); n.set_opacity(op,a)
    if mask or smart: n.add_mask(ls.MaskBackground.Black)
    if smart: ls.insert_smart_mask(I.inside_node(n, ls.NodeStack.Mask), SM[smart])
    if mask: ls.insert_fill(I.inside_node(n, ls.NodeStack.Mask)).set_source(None, tex(mask))
def group(nm, mask):
    n=ls.insert_group(top()); n.set_name(nm); n.add_mask(ls.MaskBackground.Black); ls.insert_fill(I.inside_node(n, ls.NodeStack.Mask)).set_source(None, tex(mask)); return lambda: I.inside_node(n, ls.NodeStack.Substack)
fill("Void",top(),(12,11,10),.9,0.)
def paint(nm, mask, base, stain, wear, bright, rough, metal, st=.5, wr=.35, ed=.7, bm=.95):
    """base coat, a darker uneven patina, hand wear, bright rubbed edges, dirt in this part's own joints, rubbed rims of its screws"""
    q=group(nm,mask); fill("Base",q(),base,rough,metal); fill("Patina",q(),stain,rough+.16,metal*.7,smart="Stains Surface",op=st); fill("Blotches",q(),tuple(int(v*.8) for v in stain),rough+.2,metal*.6,smart="Dirt Spots",op=st*.6)
    fill("Handled",q(),wear,rough-.12,metal,smart="Surface Worn",op=wr); fill("Rubbed edges",q(),bright,.24,bm,smart="Edges Scratched",op=ed); fill("Rubbed details",q(),bright,.26,bm,mask="metal",op=min(1,ed+.1)); fill("Dirt in joints",q(),(24,17,12),.85,0.,mask="groove",op=.82)
paint("Copper","copper",(178,128,92),(116,74,50),(204,158,120),(238,204,166),.38,.82)
paint("Gold rim","gold",(208,158,84),(138,92,42),(230,186,112),(250,222,160),.28,.92,.42,.4,.6)
paint("Dark iron","dark",(62,54,46),(38,32,27),(86,76,64),(150,132,110),.52,.5,.5,.3,.55)
paint("Dish enamel","dish",(66,112,108),(42,74,72),(92,142,136),(150,186,176),.48,.15,.45,.3,.4,.5)
paint("Dish hub","hub",(44,72,78),(28,48,54),(66,100,106),(140,176,180),.26,.4,.35,.3,.5)
paint("Ball","ball",(150,114,86),(98,68,48),(174,138,106),(214,178,140),.44,.35,.55,.35,.4,.7)
paint("Port rim","glass",(46,54,56),(28,32,34),(70,82,84),(160,190,192),.22,.6,.3,.3,.7)
paint("Lamp glass","green",(70,170,52),(46,120,34),(104,206,84),(190,240,170),.16,0.,.2,.2,.2,0.)
paint("Red insulation","red",(168,36,26),(112,20,15),(198,66,50),(226,120,96),.42,0.,.4,.35,.3,0.)
paint("Fuse caps","yellow",(208,160,44),(148,104,22),(230,190,86),(250,226,150),.32,.7,.35,.35,.6)
n=ls.insert_group(top()); n.set_name("Age"); q=lambda: I.inside_node(n, ls.NodeStack.Substack)
fill("Dirt in the corners",q(),(22,17,13),.86,0.,smart="Dirt Cavities",op=.5); fill("Dust",q(),(134,116,96),.85,0.,smart="Dust Subtle",op=.06)
par={"fileFormat":"png","bitDepth":"8","dithering":False,"paddingAlgorithm":"infinite","sizeLog2":[12,11]}
m={"fileName":"BASE","parameters":par,"channels":[{"destChannel":c,"srcChannel":c,"srcMapType":"documentMap","srcMapName":"basecolor"} for c in "RGB"]}
o={"fileName":"ORM","parameters":par,"channels":[{"destChannel":d,"srcChannel":"L","srcMapType":y,"srcMapName":x} for d,(y,x) in zip("RGB",(("meshMap","ambient_occlusion"),("documentMap","roughness"),("documentMap","metallic")))]}
q=ex.export_project_textures({"exportPath":W+"ex","exportShaderParams":False,"defaultExportPreset":"x","exportPresets":[{"name":"x","maps":[m,o]}],"exportList":[{"rootPath":S.name()}]}); print(q.status,q.message); p.save(); print("saved")
