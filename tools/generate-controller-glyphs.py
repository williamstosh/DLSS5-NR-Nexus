from pathlib import Path
import argparse, hashlib, zipfile, xml.etree.ElementTree as ET, math, json
import numpy as np
from svg.path import parse_path, Move
from shapely.geometry import LineString
from shapely.ops import unary_union, polygonize
import mapbox_earcut
# Offline source-only generation. Dependencies: svg.path 7.1, shapely 2.2,
# numpy, mapbox-earcut 2.1. Output has no parsing or asset runtime dependency.
# Kenney Input Prompts 1.5A, CC0 1.0: https://kenney.nl/assets/input-prompts
parser=argparse.ArgumentParser(description="Convert official Kenney Input Prompts SVG archive to normalized triangle geometry")
parser.add_argument("archive",type=Path)
parser.add_argument("header",type=Path)
parser.add_argument("manifest",type=Path)
args=parser.parse_args()
archive=args.archive
z=zipfile.ZipFile(archive)
def paths(folder, names):return [folder+'/Vector/'+x+'.svg' for x in names]
xb=paths('Xbox Series',['xbox_button_y_outline','xbox_button_b_outline','xbox_button_a_outline','xbox_button_x_outline','xbox_dpad_up_outline','xbox_dpad_right_outline','xbox_dpad_down_outline','xbox_dpad_left_outline','xbox_lb_outline','xbox_rb_outline','xbox_lt_outline','xbox_rt_outline','xbox_ls_outline','xbox_rs_outline','xbox_button_view_outline','xbox_button_menu_outline'])
ps=paths('PlayStation Series',['playstation_button_triangle_outline','playstation_button_circle_outline','playstation_button_cross_outline','playstation_button_square_outline','playstation_dpad_up_outline','playstation_dpad_right_outline','playstation_dpad_down_outline','playstation_dpad_left_outline','playstation_trigger_l1_outline','playstation_trigger_r1_outline','playstation_trigger_l2_outline','playstation_trigger_r2_outline','playstation_button_l3_outline','playstation_button_r3_outline','playstation5_button_create_outline','playstation5_button_options_outline'])
sw=paths('Nintendo Switch',['switch_button_x_outline','switch_button_a_outline','switch_button_b_outline','switch_button_y_outline','switch_dpad_up_outline','switch_dpad_right_outline','switch_dpad_down_outline','switch_dpad_left_outline','switch_button_l_outline','switch_button_r_outline','switch_button_zl_outline','switch_button_zr_outline','switch_stick_l_press','switch_stick_r_press','switch_button_minus_outline','switch_button_plus_outline'])
joy=sw[:4]+paths('Nintendo Switch',['switch_buttons_up_outline','switch_buttons_right_outline','switch_buttons_down_outline','switch_buttons_left_outline'])+sw[8:]
ps4=ps[:14]+paths('PlayStation Series',['playstation4_button_share_outline','playstation4_button_options_outline'])
all_styles=[xb,ps,sw,joy,ps4]
unique=list(dict.fromkeys(x for style in all_styles for x in style))
def rings_from(d):
 rings=[];ring=[]
 def close():
  if len(ring)>=3:
   if ring[0]!=ring[-1]:ring.append(ring[0])
   rings.append(ring.copy())
  ring.clear()
 for seg in parse_path(d):
  if isinstance(seg,Move):
   close();ring.append((seg.end.real,seg.end.imag));continue
  if not ring:ring.append((seg.start.real,seg.start.imag))
  length=seg.length(error=0.001)
  # Uniform samples preserve all source commands; straight lines are not subdivided.
  count=max(1,math.ceil(length/.50)) if seg.__class__.__name__ not in ('Line','Close') else 1
  for j in range(1,count+1):
   point=seg.point(j/count);xy=(point.real,point.imag)
   if xy!=ring[-1]:ring.append(xy)
 close();return rings
def winding(pt,ring):
 x,y=pt.x,pt.y;n=0
 for (a,b),(c,d) in zip(ring,ring[1:]):
  side=(c-a)*(y-b)-(d-b)*(x-a)
  if b<=y<d and side>0:n+=1
  elif d<=y<b and side<0:n-=1
 return n
def geometry(data, source_canvas=False):
 rt=ET.fromstring(data); polys=[]
 for e in rt.iter():
  assert 'transform' not in e.attrib
  if e.tag.rsplit('}',1)[-1]!='path':continue
  if e.attrib.get('fill')=='none':continue
  assert e.attrib.get('fill','#000000')=='#FFFFFF'
  rings=rings_from(e.attrib['d'])
  faces=polygonize(unary_union([LineString(r) for r in rings if len(r)>3]))
  for face in faces:
   w=sum(winding(face.representative_point(),r) for r in rings)
   if w%2 if e.attrib.get('fill-rule')=='evenodd' else w!=0:polys.append(face)
 original=unary_union(polys)
 shape=original.simplify(.025,preserve_topology=True)
 if abs(shape.area-original.area)>max(.05,original.area*.001):
  shape=original
 assert original.hausdorff_distance(shape)<=.026
 assert abs(shape.area-original.area)<=max(.05,original.area*.001)
 if shape.geom_type=='Polygon': pieces=[shape]
 elif shape.geom_type=='MultiPolygon':pieces=list(shape.geoms)
 else:raise ValueError(shape.geom_type)
 x0,y0,x1,y1=shape.bounds; factor=max(x1-x0,y1-y0); cx=(x1+x0)/2;cy=(y1+y0)/2
 if source_canvas:factor=64;cx=32;cy=32
 triangles=[];tri_area=0
 for piece in pieces:
  contours=[np.array(piece.exterior.coords[:-1])]+[np.array(h.coords[:-1]) for h in piece.interiors]
  pts=np.concatenate(contours); ends=np.cumsum([len(c) for c in contours],dtype=np.uint32)
  idx=mapbox_earcut.triangulate_float64(pts,ends).reshape(-1,3)
  for t in idx:
   a,b,c=pts[t];tri_area+=abs(np.linalg.det(np.array([b-a,c-a])))*.5
   triangles.extend((float((x-cx)/factor),float((y-cy)/factor)) for x,y in pts[t])
 assert abs(tri_area-shape.area)<max(.01,shape.area*.0001),(tri_area,shape.area)
 return triangles,shape.area,original.area,shape.bounds

lines=['// Generated from official Kenney Input Prompts 1.5A (CC0 1.0).',
       '// Regenerate with tools/generate-controller-glyphs.py; source hashes in controller_kenney_source.json.',
       '#pragma once','#include <cstdint>','#include <cstddef>',
       'namespace renodx::addons::dlss5::ui::controller::kenney {',
       'struct Point { int16_t x, y; };',
       'struct Icon { const Point* points; size_t count; };','struct Controller { Icon icon; float left, top, right, bottom; };']
manifest={'source':'Kenney Input Prompts 1.5A CC0 1.0 (official archive)',
          'url':'https://kenney.nl/assets/input-prompts',
          'archive_sha256':hashlib.sha256(archive.read_bytes()).hexdigest(),
          'simplification_source_px':0.025,'icons':[]}
for i,name in enumerate(unique):
 data=z.read(name); tris,area,original,_=geometry(data)
 packed=[(round(x*32768),round(y*32768)) for x,y in tris]
 assert all(abs(v)<=16384 for p in packed for v in p)
 lines.append(f'inline constexpr Point icon_{i}[] = {{')
 for j in range(0,len(packed),12):lines.append('  '+','.join('{%d,%d}'%p for p in packed[j:j+12])+',')
 lines.append('};')
 manifest['icons'].append({'name':name,'sha256':hashlib.sha256(data).hexdigest(),'triangles':len(tris)//3,
                           'filled_area':round(area,4),'original_filled_area':round(original,4)})
lines.append('inline constexpr Icon styles[5][16] = {')
for style in all_styles:
 lines.append('  {'+', '.join('{icon_%d, sizeof(icon_%d)/sizeof(Point)}'%(unique.index(x),unique.index(x)) for x in style)+'},')
lines.append('};')
controller_sources=paths('Xbox Series',['controller_xbox360','controller_xboxone','controller_xboxseries'])+paths('PlayStation Series',['controller_playstation4','controller_playstation5'])+paths('Nintendo Switch',['controller_switch_pro','switch_joycon_left','switch_joycon_right','switch_joycon'])+paths('Nintendo Switch 2',['controller_switch_pro'])
manifest['controllers']=[]
bounds_all=[]
for i,name in enumerate(controller_sources):
 data=z.read(name); tris,area,original,bounds=geometry(data,True)
 packed=[(round(x*32768),round(y*32768)) for x,y in tris]
 assert all(abs(v)<=16384 for p in packed for v in p)
 lines.append(f'inline constexpr Point controller_{i}[] = {{')
 for j in range(0,len(packed),12):lines.append('  '+','.join('{%d,%d}'%p for p in packed[j:j+12])+',')
 lines.append('};')
 bounds_all.append(bounds)
 manifest['controllers'].append({'name':name,'sha256':hashlib.sha256(data).hexdigest(),'triangles':len(tris)//3,
      'filled_area':round(area,4),'original_filled_area':round(original,4),'source_bounds':[round(v,4) for v in bounds]})
lines.append('inline constexpr Controller controllers[] = {')
for i,bounds in enumerate(bounds_all):
 lines.append('  {{controller_%d, sizeof(controller_%d)/sizeof(Point)}, %s},'%(i,i,', '.join('%.5ff'%b for b in bounds)))
lines.extend(['};','}  // namespace renodx::addons::dlss5::ui::controller::kenney'])
args.header.write_text('\n'.join(lines)+'\n',encoding='utf-8')
args.manifest.write_text(json.dumps(manifest,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
print('SVG',len(unique),'triangles',sum(x['triangles'] for x in manifest['icons']),'area matches all')
