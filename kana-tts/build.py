"""Build the editable Scratch project and standalone sprite. CC0-1.0."""
import hashlib
import json
from zipfile import ZipFile, ZIP_DEFLATED
from pathlib import Path
import numpy as np
from voice import RATE, inventory, synth, wav

OUT=Path(__file__).parent
assets={}
def asset(name,data,ext):
    key=hashlib.md5(data).hexdigest()
    path=key+'.'+ext
    assets[path]=data
    return dict(name=name,assetId=key,md5ext=path,dataFormat=ext)

units=inventory()
clips={}
canon={}
lookup={}
vowels={}
for kana,cv in units.items():
    if cv not in canon:
        canon[cv]=kana
        clips[kana]=synth(*cv)
    lookup[kana]=canon[cv]
    vowels[kana]=dict(zip('aiueoN','あいうえおん'))[cv[1]]
for k,a in zip('ぁぃぅぇぉゃゅょゎ','あいうえおやゆよわ'):
    lookup[k]=a
    vowels[k]=vowels[a]
for k in list(lookup):
    kat=''.join(chr(ord(x)+96) for x in k)
    lookup[kat]=lookup[k]
    vowels[kat]=vowels[k]
for marks,ms in [('っッ',114),('、 ,，　',210),('。.!！?？',380)]:
    clips[marks[0]]=np.zeros(round(RATE*ms/1000))
    for k in marks:
        lookup[k]=marks[0]
        vowels[k]=''
sounds=[dict(**asset(k,wav(s),'wav'),rate=RATE,sampleCount=len(s),format='') for k,s in clips.items()]

def costume(name,w,h,art):
    svg=f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}" viewBox="0 0 {w} {h}">{art}</svg>'
    return dict(**asset(name,svg.encode(),'svg'),bitmapResolution=1,rotationCenterX=w//2,rotationCenterY=h//2)

faces=[]
for label,heights in [('待機',[4]*5),('発声',[9,20,32,16,7])]:
    bars=''.join(f'<rect x="{53+i*12}" y="{106-h/2}" width="6" height="{h}" rx="3" fill="#116963"/>' for i,h in enumerate(heights))
    faces.append(costume(label,160,148,'''<path stroke="#152e46" stroke-width="6" d="M80 12V40"/><circle cx="80" cy="11" r="10" fill="#ff8064"/>
    <rect y="60" width="160" height="46" rx="13" fill="#ffad56"/><rect x="11" y="29" width="138" height="113" rx="36" fill="#132e45"/>
    <rect x="15" y="32" width="130" height="103" rx="33" fill="#69e3ca"/><rect x="27" y="44" width="106" height="43" rx="20" fill="#132e45"/>
    <g fill="#fff9ec"><rect x="49" y="55" width="11" height="21" rx="5"/><rect x="100" y="55" width="11" height="21" rx="5"/></g>'''+bars))

# Explicit Scratch block graph. A Ref distinguishes a block ID from a literal.
class Ref(str): pass
blocks={}
def block(op,fields=None,**inputs):
    key=Ref('pod'+str(len(blocks)))
    args={}
    for name,val in inputs.items():
        if isinstance(val,Ref):
            child=blocks[val]
            child['parent']=key
            if child['shadow']: args[name]=[1,val]
            elif name.startswith('SUBSTACK') or name=='CONDITION': args[name]=[2,val]
            else: args[name]=[3,val,[10,'']]
        elif isinstance(val,list): args[name]=[3,val,[10,'']]
        else: args[name]=[1,[10 if isinstance(val,str) else 4,str(val)]]
    blocks[key]=dict(opcode=op,next=None,parent=None,inputs=args,fields=fields or {},shadow=False,topLevel=False)
    return key

def chain(*keys):
    for a,b in zip(keys,keys[1:]):
        blocks[a]['next']=b
        blocks[b]['parent']=a
    return keys[0]

def script(x,*keys): blocks[chain(*keys)].update(topLevel=True,x=x,y=50)
def shadow(key):
    blocks[key]['shadow']=True
    return key

def variable(name): return [12,name,'pod:'+name]
def assign(name,value): return block('data_setvariableto',{'VARIABLE':variable(name)[1:]},VALUE=value)
def advance(): return block('data_changevariableby',{'VARIABLE':variable('位置')[1:]},VALUE=1)
def eq(a,b): return block('operator_equals',OPERAND1=a,OPERAND2=b)
def cond(test,yes,no=None):
    if no is None: return block('control_if',CONDITION=test,SUBSTACK=yes)
    return block('control_if_else',CONDITION=test,SUBSTACK=yes,SUBSTACK2=no)
def arg(): return block('argument_reporter_string_number',{'VALUE':['かな',None]})
def letter(i): return block('operator_letter_of',LETTER=i,STRING=variable('発音'))
def row(text): return block('data_itemnumoflist',{'LIST':['表記','pod:表記']},ITEM=text)
def item(name): return block('data_itemoflist',{'LIST':[name,'pod:'+name]},INDEX=variable('番号'))
def face(name): return block('looks_switchcostumeto',COSTUME=shadow(block('looks_costume',{'COSTUME':[name,None]})))

mut=dict(tagName='mutation',children=[],proccode='読み上げる %s',argumentids='["phrase"]',warp='false')
proto=shadow(block('procedures_prototype',phrase=shadow(arg())))
blocks[proto]['mutation']=dict(**mut,argumentnames='["かな"]',argumentdefaults='[""]')
def call(value):
    key=block('procedures_call',phrase=value)
    blocks[key]['mutation']=mut.copy()
    return key

import sys
from reading import WORDS, phrases
sentences=phrases(Path(sys.argv[1]),lookup) if len(sys.argv)>1 else {}

# A non-yielding first pass: prefer complete sentences, else longest word.
def index(name,value): return block('data_itemnumoflist',{'LIST':[name,'pod:'+name]},ITEM=value)
def length(value): return block('operator_length',STRING=value)
def join(a,b): return block('operator_join',STRING1=a,STRING2=b)
def add(a,b): return block('operator_add',NUM1=a,NUM2=b)
def source(i): return block('operator_letter_of',LETTER=i,STRING=variable('原文'))
pos=variable('位置')
convert=dict(tagName='mutation',children=[],proccode='原文をかなに変換',argumentids='[]',warp='true')
convert_proto=shadow(block('procedures_prototype'))
blocks[convert_proto]['mutation']=dict(**convert,argumentnames='[]',argumentdefaults='[]')
convert_call=block('procedures_call')
blocks[convert_call]['mutation']=convert
probe=chain(assign('候補',join(variable('候補'),source(add(pos,length(variable('候補')))))),
            assign('番号',index('単語',variable('候補'))),
            cond(block('operator_gt',OPERAND1=variable('番号'),OPERAND2=0),
                 chain(assign('読み',item('読み方')),assign('幅',length(variable('候補'))))))
scan=chain(assign('候補',''),assign('読み',source(pos)),assign('幅',1),
           block('control_repeat',TIMES=max(map(len,WORDS)),SUBSTACK=probe),
           assign('発音',join(variable('発音'),variable('読み'))),assign('位置',add(pos,variable('幅'))))
script(1300,block('procedures_definition',custom_block=convert_proto),
       assign('番号',index('セリフ',variable('原文'))),
       cond(eq(variable('番号'),0),chain(assign('位置',1),assign('発音',''),
           block('control_repeat_until',CONDITION=block('operator_gt',OPERAND1=pos,OPERAND2=length(variable('原文'))),SUBSTACK=scan)),
           assign('発音',item('セリフの読み'))))
first=variable('文字')
pair=block('operator_join',STRING1=first,STRING2=letter(block('operator_add',NUM1=pos,NUM2=1)))
parse=chain(assign('番号',row(pair)),cond(eq(variable('番号'),0),assign('番号',row(first)),
    cond(eq(block('operator_length',STRING=item('表記')),2),advance())),
    assign('音節',item('音名')),assign('母音',item('母音表')))
play=block('sound_playuntildone',SOUND_MENU=variable('音節'))
play_menu=shadow(block('sound_sounds_menu',{'SOUND_MENU':['あ',None]}))
blocks[play_menu]['parent']=play
blocks[play]['inputs']['SOUND_MENU'][2]=play_menu
loop=chain(assign('文字',letter(pos)),cond(eq(first,'ー'),assign('音節',variable('母音')),parse),
    cond(block('operator_not',OPERAND=eq(variable('音節'),'')),play),advance())
# Boolean inputs have no text shadow.
for b in blocks.values():
    if b['opcode']=='operator_not': b['inputs']['OPERAND']=[2,b['inputs']['OPERAND'][1]]
script(510,block('procedures_definition',custom_block=proto),assign('原文',arg()),convert_call,
       assign('位置',1),assign('母音',''),face('発声'),
       block('control_repeat_until',CONDITION=block('operator_gt',OPERAND1=pos,OPERAND2=length(variable('発音'))),SUBSTACK=loop),face('待機'))
example='こんにちわ、カナポッドです。'
script(36,block('event_whenflagclicked'),face('待機'),block('control_forever',SUBSTACK=chain(
    block('sensing_askandwait',QUESTION='例：今日は学校へ行きます。空欄でも試せるよ！'),
    cond(eq(block('sensing_answer'),''),call(example),call(block('sensing_answer'))))))

def target(stage,name,costumes):
    return dict(isStage=stage,name=name,variables={},lists={},broadcasts={},blocks={},comments={},currentCostume=0,costumes=costumes,sounds=[],volume=100,layerOrder=int(not stage))
sprite=target(False,'Kana Pod',faces)
sprite.update(blocks=blocks,sounds=sounds,visible=True,x=0,y=-20,size=100,direction=90,draggable=False,rotationStyle="don't rotate",
    variables={'pod:'+k:[k,''] for k in ['文字','位置','番号','母音','音節','原文','発音','候補','読み','幅']},
    lists={'pod:'+k:[k,list(v)] for k,v in [('表記',lookup),('音名',lookup.values()),('母音表',vowels.values()),
        ('単語',WORDS),('読み方',WORDS.values()),('セリフ',sentences),('セリフの読み',sentences.values())]})

def bundle(path,name,data):
    with ZipFile(OUT/path,'w',ZIP_DEFLATED) as z:
        z.writestr(name,json.dumps(data,ensure_ascii=False))
        for key,content in assets.items(): z.writestr(key,content)

bundle('KanaPod.sprite3','sprite.json',sprite)
back=costume('Studio',480,360,'''<rect width="480" height="360" fill="#fff6e7"/>
<circle cx="240" cy="194" r="105" fill="#ffe7ba"/><ellipse cx="240" cy="276" rx="76" ry="7" fill="#ebcfa0"/>
<path stroke="#ff8667" stroke-width="6" stroke-linecap="round" d="M93 193v12m12-28v44m12-35v26m12-18v10m222-10v10m12-18v26m12-35v44m12-28v12"/>
<text x="26" y="39" fill="#16354b" font-family="Sans Serif" font-size="20" font-weight="bold">KANA POD</text>
<circle cx="442" cy="32" r="7" fill="#20b79b"/>''')
stage=target(True,'Stage',[back])
stage.update(tempo=60,videoTransparency=50,videoState='off',textToSpeechLanguage=None)
bundle('KanaPod.sb3','project.json',dict(targets=[stage,sprite],monitors=[],extensions=[],meta=dict(semver='3.0.0',vm='0.2.0',agent='Kana Pod CC0-1.0')))
print(len(clips),'sounds;',len(lookup),'spellings')
(OUT/'preview.wav').write_bytes(wav(np.concatenate([clips[lookup[k]] for k in example])))
