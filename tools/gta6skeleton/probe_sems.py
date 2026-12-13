import json,numpy as np
B=r'D:\GTA6WorkSpace\VISE\out\rpf9_lucia_full\packs\models'
S='cs_lucia_head_fr1_lat_000_y_full.#dr_at_0000000061B29010_child_00000440'
sk=json.load(open(B+'\\'+S+'.skin.json',encoding='utf-8'))['Meshes'][0]
raw=np.fromfile(B+'\\'+S+'.model_0_geometry_0.vtx.bin',dtype=np.uint8)
f=sk['FormatSlots']; n=sk['VertexCount']
def sl(s):
    o,z=f[3*s],f[3*s+1]
    return raw[o:o+z*n].reshape(n,-1)
for s in (16,17,20,21,24,25,26):
    a=sl(s); print('sem%2d size%d max%3d zero%%=%.1f'%(s,f[3*s+1],a.max(),100*(a==0).all(1).mean()))
w16=sl(16).astype(int); w17=sl(17).astype(int)
print('sum16==255 %.3f  sum16+sum17==255 %.3f'%((w16.sum(1)==255).mean(),((w16.sum(1)+w17.sum(1))==255).mean()))
j20=sl(20).astype(int); j21=sl(21).astype(int)
print('j20 max %d  j21 max %d  all<51 %s'%(j20.max(),j21.max(),bool((np.vstack([j20,j21]).max()<51))))
print('influence count dist (weights>0, 8 slots):',np.bincount((np.hstack([w16,w17])>0).sum(1)).tolist())
