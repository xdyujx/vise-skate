"""Split retail rigid parts at the rig's authored pivots, retaining the retail material keys."""
from pathlib import Path
import numpy as np
import sys,struct,runpy,hashlib
here=Path(__file__).resolve().parent
sys.path.insert(0,str(here))
import retail_board as rb
import rhash
park=runpy.run_path(str(here/'prepare-park-pieces.py'))
assets,model,root,game,exe=map(Path,sys.argv[1:])
sk=rb.Skater((assets/'skater.glb').read_bytes())
original=(root/'original'/rb.MODEL).read_bytes()
_,dr,_=rb.parse(original)
mesh,_=rb.assemble(sk,dr.bmin,dr.bmax)
base=model.read_bytes()
assert rb.sha(base)=='5c508bc38108818d624b24aa3eee5c5339149b036d982a414327e7014f41d3e2'
_,_,sf,gf=struct.unpack_from('<4I',base)
skin=sk.doc['skins'][0]
names=[sk.doc['nodes'][i]['name'] for i in skin['joints']]
inv=np.frombuffer(sk.view(sk.doc['accessors'][skin['inverseBindMatrices']]['bufferView']),'<f4').reshape(-1,4,4).transpose(0,2,1)
boneids=[]
for part,*_ in rb.PARTS:
    aa=sk.parts[part][0]['attributes']
    ji=np.frombuffer(sk.view(sk.doc['accessors'][aa['JOINTS_0']]['bufferView']),'<u2').reshape(-1,4)
    ww=np.frombuffer(sk.view(sk.doc['accessors'][aa['WEIGHTS_0']]['bufferView']),'<f4').reshape(-1,4)
    assert np.all(ww.max(1)==1)
    for k in ji[np.arange(len(ji)),ww.argmax(1)]:
        boneids.append(1 if 'FRONT' in names[k] else 2 if 'BACK' in names[k] else 0)
out=root/'contact'/'addon'
out.mkdir(exist_ok=True,parents=True)
import subprocess
typ=subprocess.run([str(exe),'cat',game.as_posix()+'/'+park['DONOR_TYP']],check=True,capture_output=True).stdout
if not any(typ[:16]):typ=typ[16:]
assert len(typ)==720896
offset=np.array(mesh.pos[0])-sk.positions('Board')[0]
header=['// Generated from the local skater bind pose.']
def row(v):
    return '{'+','.join(f'{x:.9f}f' for x in v)+'}'
for ix,tag in enumerate(['SKATEBOARD_ROOT','TRUCK_FRONT','TRUCK_BACK']):
    name=['vsc_deck01','vsc_hangerf01','vsc_hangerb01'][ix]
    mat=inv[names.index(tag)]
    pivot=np.linalg.inv(mat)[:3,3] if ix else -offset
    origin=offset+pivot
    part=rb.Mesh()
    lookup={}
    for tri in mesh.tris:
        ids=[boneids[i] for i in tri]
        # Flexible bushings stay anchored to the fixed base plate.
        if min(ids)!=ix: continue
        face=[]
        for i in tri:
            if i not in lookup:
                lookup[i]=part.vert(tuple(float(x) for x in np.array(mesh.pos[i])-origin),mesh.nrm[i],mesh.uv[i])
            face.append(lookup[i])
        part.tris.append(tuple(face))
    # Keep the original bounds/collision absent on auxiliary visual meshes.
    blob=rb.align_graphics(rb.dw.transplant(base[16:],sf,gf,[part],1,None))
    _,d,slots=rb.parse(blob)
    lo,hi=part.bounds()
    arche=park['archetype'](typ,name,lo,hi)
    (out/(name+'.zdr')).write_bytes(blob)
    (out/(name+'.ztyp')).write_bytes(arche)
    print(name,len(blob),len(part.tris),origin,hex(rhash.mm3_64(name)))
    header.append('constexpr uint64_t kModel%d = 0x%016xULL;'%(ix,rhash.mm3_64(name)))
    if ix:
        header.append('constexpr M3 kInv%d = {{%s}};'%(ix,','.join(row(v) for v in mat[:3,:3])))
        header.append('constexpr float kPivot%d[3] = %s;'%(ix,row(origin)))
(here.parents[1]/'src'/'truck_bind.inl').write_text('\n'.join(header)+'\n')
