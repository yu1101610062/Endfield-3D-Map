"""Generate component wire descriptors from explicit local native evidence.

Only layout/registration facts are emitted, never a template-name route table.
See research/component_schema/README.md for the captured version and command.
"""
import argparse,json,struct,pefile,re,hashlib
from types import SimpleNamespace
from pathlib import Path
BASE=Path(__file__).resolve().parents[2]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('--metadata',type=Path,required=True)
parser.add_argument('--metadata-header',type=Path,required=True)
parser.add_argument('--assembly',type=Path,required=True)
parser.add_argument('--types-array',type=lambda x:int(x,0),required=True)
parser.add_argument('--resource-version',type=int,required=True)
parser.add_argument('--registry',type=Path,default=BASE/'research/component_schema/component-union-registry.json')
parser.add_argument('--action-registry',type=Path,default=BASE/'research/component_schema/action-union-registry.json')
parser.add_argument('--condition-registry',type=Path,default=BASE/'research/component_schema/condition-union-registry.json')
parser.add_argument('--getter-registry',type=Path,default=BASE/'research/component_schema/getter-union-registry.json')
parser.add_argument('--header-registry',type=Path,default=BASE/'research/component_schema/header-union-registry.json')
parser.add_argument('--script-trigger-registry',type=Path,default=BASE/'research/component_schema/script-trigger-volume-union-registry.json')
parser.add_argument('--script-module-registry',type=Path,default=BASE/'research/component_schema/script-module-union-registry.json')
parser.add_argument('--game-condition-registry',type=Path,default=BASE/'research/component_schema/game-condition-union-registry.json')
parser.add_argument('--unmanaged-fields',type=Path,default=BASE/'research/component_schema/unmanaged-field-layouts.json')
parser.add_argument('--output',type=Path,default=BASE/'native/assets/interactive_capabilities_schema.inc')
parser.add_argument('--json-output',type=Path)
args=parser.parse_args()
field_layouts=json.loads(args.unmanaged_fields.read_text(encoding='utf-8'))
unmanaged_fields=field_layouts['layouts']
meta=args.metadata.read_bytes()
header=args.metadata_header.read_text().split('typedef struct Il2CppGlobalMetadataHeader')[1].split('} Il2CppGlobalMetadataHeader')[0]
names=re.findall(r'int32_t (\w+);',header)
layout=dict(zip(names,struct.unpack_from('<'+'I'*len(names),meta)))
if layout['version']!=29:raise ValueError('Only verified metadata version 29 is supported')
def metadata_string(index):
 start=layout['stringOffset']+index
 if not 0<=index<layout['stringSize']:raise ValueError('Invalid metadata string index')
 return meta[start:meta.index(b'\0',start)].decode('utf8')
def metadata_method(index):
 row=struct.unpack_from('<6I4H',meta,layout['methodsOffset']+index*32)
 return dict(name=metadata_string(row[0]),returns=row[2],paramStart=row[3])
def metadata_type(index,row):
 return dict(index=index,name=metadata_string(row[1])+'.'+metadata_string(row[0]),parent=row[4],
  fields=[dict(name=metadata_string(n),type=t) for n,t,_ in struct.iter_unpack('<3I',
   meta[layout['fieldsOffset']+row[8]*12:layout['fieldsOffset']+(row[8]+row[19])*12])],
  methods=[metadata_method(i) for i in range(row[9],row[9]+row[17])])
m=SimpleNamespace(b=meta,h=layout,s=metadata_string,typedesc=metadata_type,
 types=list(struct.iter_unpack('<17I8H2I',meta[layout['typeDefinitionsOffset']:layout['typeDefinitionsOffset']+layout['typeDefinitionsSize']])))
pe=pefile.PE(str(args.assembly),fast_load=True);image=pe.OPTIONAL_HEADER.ImageBase;types=args.types_array
def q(a):return struct.unpack('<Q',pe.get_data(a-image,8))[0]
def u(a):return struct.unpack('<I',pe.get_data(a-image,4))[0]
byid={t[2]:(i,t) for i,t in enumerate(m.types)}
def full(index):
 t=m.types[index]
 if t[3] in byid:return full(byid[t[3]][0])+'.'+m.s(t[0])
 return (m.s(t[1])+'.' if m.s(t[1]) else '')+m.s(t[0])
byname={full(i):(i,t) for i,t in enumerate(m.types)}
def type_parts(p):
 k=(u(p+8)>>16)&255;d=q(p)
 if k in [17,18]:return k,full(d),d,[]
 if k==21:
  n=type_parts(q(d))[1];inst=q(d+8);args=[q(q(inst+8)+8*i) for i in range(u(inst))];return k,n+'<'+','.join(type_parts(x)[1] for x in args)+'>',d,args
 if k in [29,16,15]:return k,{29:'array',16:'byref',15:'pointer'}[k]+'<'+type_parts(d)[1]+'>',d,[d]
 return k,{2:'bool',3:'char',4:'i8',5:'u8',6:'i16',7:'u16',8:'i32',9:'u32',10:'i64',11:'u64',12:'f32',13:'f64',14:'string'}.get(k,'kind'+str(k)),d,[]
wrappers={}
for i,t in enumerate(m.types):
 if not m.s(t[0]).endswith('ForMemoryPack'):continue
 desc=m.typedesc(i,t)
 for meth in desc['methods']:
  if meth['name']=='GetValue':
   kind,name,_,_=type_parts(q(types+8*meth['returns']))
   if kind in [17,18,21]:wrappers[name]=(i,t)
def fields(wrapper):
 parents=[];cur=wrapper
 while cur:
  d=m.typedesc(*cur);parents.append(d)
  if d['parent']==131971:break
  cur=byid.get(d['parent'])
 out=[]
 for d in reversed(parents):
  for meth in d['methods']:
   n=meth['name']
   if n.startswith('set___') and n.endswith('__'):
    param=struct.unpack_from('<3I',m.b,m.h['parametersOffset']+12*meth['paramStart'])[-1]
    field_name=n[6:-2];wire=node(q(types+8*param))
    for layout in unmanaged_fields:
     if layout['wrapper']==d['name'] and layout['field']==field_name:
      wire=layout['wire'];nodes[wire]={'kind':layout.get('kind','unmanaged'),**{key:value for key,value in layout.items()if key not in ['wrapper','field','wire']}}
    out.append({'name':field_name,'type':wire})
 return out
nodes={}
def node(p):
 k,name,d,args=type_parts(p)
 if name in nodes:return name
 out={'kind':'unknown'};nodes[name]=out
 if name=='Beyond.Gameplay.Actions.ActionBase':out.update(kind='union',registry='actions')
 elif name=='Beyond.Gameplay.ConditionRuntimeBase':out.update(kind='union',registry='conditions')
 elif name=='Beyond.Gameplay.Actions.PureGetter':out.update(kind='union',registry='getters')
 elif name=='Beyond.Gameplay.Actions.ActionHeader':out.update(kind='union',registry='headers')
 elif name=='Beyond.Gameplay.LevelScriptTriggerVolumeData':out.update(kind='union',registry='script_triggers')
 elif name=='Beyond.Gameplay.LevelScriptModuleData':out.update(kind='union',registry='script_modules')
 elif name=='Beyond.Gameplay.GameCondition':out.update(kind='union',registry='game_conditions')
 elif 2<=k<=14:out['kind']=name
 elif k in [16,15]:out.update(kind='reference',element=node(d))
 elif k==29:out.update(kind='list',element=node(d))
 elif k==21:
  base=name.split('<')[0]
  if base in ['System.Collections.Generic.List`1','System.Collections.Generic.HashSet`1']:out.update(kind='list',element=node(args[0]))
  elif base in ['System.Collections.Generic.Dictionary`2']:out.update(kind='map',key=node(args[0]),value=node(args[1]))
  elif base=='Beyond.SerializeFieldDictionary`2':out.update(kind='field_map',key=node(args[0]),value=node(args[1]))
  elif base=='Beyond.Optional`1':out.update(kind='optional',value=node(args[0]))
  elif name in wrappers:out.update(kind='object',fields=fields(wrappers[name]))
 elif k in [17,18]:
  td=m.typedesc(d,m.types[d]);value=next((x for x in td['fields'] if x['name']=='value__'),None)
  if value:out.update(kind='enum',value=node(q(types+8*value['type'])))
  elif name=='UnityEngine.Vector3':out.update(kind='vector',size=3)
  elif name in ['UnityEngine.Quaternion','UnityEngine.Vector4']:out.update(kind='vector',size=4)
  elif name=='UnityEngine.Vector2':out.update(kind='vector',size=2)
  elif name=='Beyond.Gameplay.Core.GameplayTag':out.update(kind='u32')
  elif name=='Beyond.Gameplay.ParamKeyValue':out.update(kind='property')
  elif name=='Beyond.Audio.AudioId':out.update(kind='u32',evidence='AudioIdFormatter.Deserialize 0x18b7d6530 read32')
  elif name=='UnityEngine.LayerMask':out.update(kind='i32',evidence='ProjectileComponentData Deserialize 0x18b3393ea ReadUnmanaged<LayerMask> 4 bytes')
  elif name=='UnityEngine.AnimationCurve':out.update(kind='animation_curve',evidence='AnimationCurveFormatter.Deserialize 0x184807840 header3/prewrap/postwrap/28-byte keys')
  elif name in wrappers:out.update(kind='object',fields=fields(wrappers[name]))
 return name
registry=json.loads(args.registry.read_text(encoding='utf-8'))
for row in registry['rows']:
 name=row['data_class'];cursor=byname.get(name);row['model_component']=False
 while cursor:
  desc=m.typedesc(*cursor)
  if desc['name']=='Beyond.Gameplay.View.ModelComponentData':row['model_component']=True;break
  cursor=byid.get(desc['parent'])
 wrapper=byname[row['data_type']];nodes[name]={'kind':'object','fields':fields(wrapper)};row['wire_type']=name
actions=json.loads(args.action_registry.read_text(encoding='utf-8'))
conditions=json.loads(args.condition_registry.read_text(encoding='utf-8'))
getters=json.loads(args.getter_registry.read_text(encoding='utf-8'))
headers=json.loads(args.header_registry.read_text(encoding='utf-8'))
script_triggers=json.loads(args.script_trigger_registry.read_text(encoding='utf-8'))
script_modules=json.loads(args.script_module_registry.read_text(encoding='utf-8'))
game_conditions=json.loads(args.game_condition_registry.read_text(encoding='utf-8'))
for row in actions['entries']+conditions['entries']+getters['entries']+headers['entries']+script_triggers['entries']+script_modules['entries']+game_conditions['entries']:
 wrapper=byname[row['data_type']]
 result=next(f for f in m.typedesc(*wrapper)['methods'] if f['name']=='GetValue')
 name=type_parts(q(types+8*result['returns']))[1]
 nodes[name]={'kind':'object','fields':fields(wrapper)};row['wire_type']=name
root=node(q(types+8*byname['Beyond.Gameplay.InteractiveTemplateData'][1][2]))
variant=node(q(types+8*byname['Beyond.Gameplay.Core.InteractiveTemplateVariant'][1][2]))
instance=node(q(types+8*byname['Beyond.Gameplay.LevelInteractiveData'][1][2]))
script=node(q(types+8*byname['Beyond.Gameplay.LevelScriptData'][1][2]))
script_brief=node(q(types+8*byname['Beyond.Gameplay.LevelScriptBriefData'][1][2]))
nodes.update(field_layouts.get('types',{}))
out={'schema':1,'resource_version':args.resource_version,'source':registry['source'],'metadata_sha256':hashlib.sha256(m.b).hexdigest(),'assembly_sha256':hashlib.file_digest(open(args.assembly,'rb'),'sha256').hexdigest(),'root':root,'variant':variant,'instance':instance,'script':script,'components':registry['rows'],'unions':{'actions':actions['entries'],'conditions':conditions['entries'],'getters':getters['entries'],'headers':headers['entries'],'script_triggers':script_triggers['entries'],'script_modules':script_modules['entries'],'game_conditions':game_conditions['entries']},'types':nodes}
out['script_brief']=script_brief
if args.json_output:args.json_output.write_text(json.dumps(out,indent=2),encoding='utf-8')
print('types',len(nodes),'unknown',sum(n['kind']=='unknown' for n in nodes.values()),'rootfields',len(nodes[root]['fields']))
print('unknown:',[k for k,v in nodes.items() if v['kind']=='unknown'][:25])

compact=json.dumps(out,separators=(',',':'))
chunks=[compact[i:i+12000] for i in range(0,len(compact),12000)]
text='// Generated from the installed MemoryPack union registry and metadata setters.\n'
text+='// Regenerate with interactive_capabilities_schema.py; do not edit instance lists.\n'
for i,chunk in enumerate(chunks):text+=f'static constexpr const char capability_schema_{i}[] = R"CAPWIRE({chunk})CAPWIRE";\n'
text+='static constexpr const char *capability_schema_parts[] = {'+','.join('capability_schema_'+str(i) for i in range(len(chunks)))+'};\n'
args.output.write_text(text,encoding='utf-8')
