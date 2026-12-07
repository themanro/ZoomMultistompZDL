"""Audited release selectors; raw ranges preserve the existing patch ABI.

Mode thresholds use float32 UI*0.01, matching shared edit handlers, then the
comparisons in the DSP. Do not infer discrete controls from small max alone.
"""
import struct

def f32(v): return struct.unpack('<f',struct.pack('<f',v))[0]
def normalized(raw): return f32(raw*f32(.01))
def ladder(raw,limits): return sum(normalized(raw)>=f32(x) for x in limits)
def groups(labels, classify, maximum=100):
    result=[]
    for raw in range(maximum+1):
        label=labels[classify(raw)]
        if not result or result[-1]['label']!=label:
            result.append({'label':label,'from':raw,'to':raw,'value':raw})
        else: result[-1]['to']=raw
    for g in result: g['value']=(g['from']+g['to'])//2
    return result

SELECTORS={
 'Tonic':{
   'Mode':groups(['Decim','Crush','FM','Ring'],lambda r:ladder(r,[.25,.5,.75])),
   'Order':groups(['Fwd','Rev'],lambda r:ladder(r,[.5])),
 },
 'Rooms6':{'Mode':groups(['Room','Digit','Peak','Gate','Wave','Gong'],lambda r:r,5)},
 'Rooms':{'Mode':groups(['Room','Digit','Peak','Gate','Wave','Gong'],lambda r:min(5,int(f32(normalized(r)*f32(5.999)))))},
 'Spool':{'Div':groups(['1/16','1/8T','1/8','1/8.','1/4','1/4.'],lambda r:ladder(r,[.16666667,.33333334,.5,.6666667,.8333333]))},
 'Hydra':{'Div':groups(['Grain','1/32','1/16T','1/16','1/8T','1/8','1/8.','1/4'],lambda r:ladder(r,[.0625,.1875,.3125,.4375,.5625,.6875,.8125]))},
 'Spiral':{'Div':groups(['1/32','1/16T','1/16','1/8T','1/8','1/8.','1/4','1/4.'],lambda r:ladder(r,[.125,.25,.375,.5,.625,.75,.875]))},
 'Rewire':{'Route':groups(['BDRCS','SCRDB','DSBCR','RCSBD','SBRDC'],lambda r:ladder(r,[.2,.4,.6,.8]))},
 'Stasis':{'Capture':groups(['Stomp','Release','Hold'],lambda r:r,2)},
 # Chopdly (Delay 947): every value is a named step; the DSP reads
 # round(norm*100) like Stasis. Order must match chopdly.c.
 'Chopdly':{
   'Chops':groups(['Trans']+[str(i) for i in range(1,17)],lambda r:r,16),
   'Order':groups(['Fwd','Back','Swap','Skip','Stutr','Build']+[f'Mix{i}' for i in range(1,9)]
                  +[f'Rpt{i}' for i in range(1,7)]+['Rand','Chaos'],lambda r:r,21),
   'Pitch':groups(['-12','-7','-5','Unity','+5','+7','+12','Oct+','Oct-','Octs','Fifth','Some','Wild'],lambda r:r,12),
   'Reverse':groups(['Off','Few','Alt','Half','Most','All','Ping','Scatr'],lambda r:r,7),
   'Stretch':groups(['1/4','1/3','1/2','3/4','Off','1.5x','2x'],lambda r:r,6),
 },
 # Droplets (Delay 492): step numbers must match droplets.c's tables.
 'Droplets':{
   'Pitch':groups(['-24','-12','-7','-5','-3','Unity','+3','+5','+7','+12','+24'],lambda r:r,10),
   'Pattern':groups(['Off','Oct','Oct-','Fifth','Pwr','Maj','Min','Down','Sus','Pent','Wide'],lambda r:r,10),
 },
 'Carillon':{
   'Key':groups(['C','C#','D','D#','E','F','F#','G','G#','A','A#','B'],lambda r:r,11),
   'Scale':groups(['Free','Chrom','Major','Minor','Dor','Pent','MinPt','Whole','Fifth','Oct'],lambda r:r,9),
 },
 'Deform':{
   'Split':groups(['Low','Mid','High'],lambda r:r,2),
   'Mode':groups(['Bit','Redux','Both'],lambda r:r,2),
 },
 'Chimera':{
   'Move':groups(['Pick','Slow','Fast','Chat'],lambda r:r,3),
 },
 # LFO (Delay 425): every value is a named step; lfo.c reads round(norm*100).
 'LFO':{
   'Slot':groups(['Off','1','2','3','4','5','6'],lambda r:r,6),
   'Knob':groups([str(i) for i in range(1,10)],lambda r:r,8),
   'Shape':groups(['Sine','Tri','SawUp','SawDn','Sqr','Rand','Drift'],lambda r:r,6),
   'Sync':groups(['Off','4bar','2bar','1bar','1/2','1/4.','1/4','1/8.','1/4T','1/8','1/8T','1/16'],lambda r:r,11),
   'Mode':groups(['Mid','Up','Down'],lambda r:r,2),
   # Order as QUANT in src/custom/lfo/build.py.
   'Quant':groups(['Off','Chrom','Major','Minor','Dor','Phryg','Lyd','Mixo','HMin','PMaj','PMin','Blues','Whole','5th','Oct'],lambda r:r,14),
 },
 # ADSR (Delay 426): adsr.c reads round(norm*100).
 'ADSR':{
   'Slot':groups(['Off','1','2','3','4','5','6'],lambda r:r,6),
   'Knob':groups([str(i) for i in range(1,10)],lambda r:r,8),
   'Dir':groups(['Up','Down'],lambda r:r,1),
 },
 # Osc (Delay 427): osc.c reads round(norm*100).
 'Osc':{
   'Note':groups(['C','C#','D','D#','E','F','F#','G','G#','A','A#','B'],lambda r:r,11),
   'Octave':groups([str(i) for i in range(1,7)],lambda r:r,5),
   'Wave':groups(['Sine','Tri','Saw','Sqr','Pulse'],lambda r:r,4),
   'Mode':groups(['Add','Gate','Ring','Solo'],lambda r:r,3),
 },
 'RndmFLTR':{
   'Type':groups(['HPF','BPF','LPF'],lambda r:r,2),
   'Chara':groups(['2Pole','4Pole'],lambda r:r,1),
 },
}
TIME_FORMATS={'Spool':10,'Spiral':36,'Hydra':10}
def attach_selectors(effect):
    min_ms=TIME_FORMATS.get(effect['name'])
    for p in effect['params']:
        choices=SELECTORS.get(effect['name'],{}).get(p['name'])
        if choices and choices[-1]['to']==p['max']:
            p['choices']=choices
        if min_ms is not None and p['name']=='Time' and p['max']>=202:
            p['fmt']='sync_bpm_ms'
            p['minMs']=min_ms
    return effect

def pedal_label(label):
    return {'Release':'Rels', 'Stomp':'Stmp'}.get(label,label)

def pedal_label_c(manifest):
    """Stock GetString ABI: A4=integer value, B4=destination; return length.

    Values use at most five ASCII chars to fit a pedal column; the copy is
    bounded to the stock eight-byte string buffer. Enabled for release builds
    after the Stasis hardware confirmation.
    """
    import json
    lines=[]
    for i,p in enumerate(manifest['params']):
        choices=SELECTORS.get(manifest['effect_name'],{}).get(p['name'])
        if not choices: continue
        if choices[-1]['to']!=p['max']: raise ValueError('selector range mismatch')
        lines += [f'int ZDL_GetLabel_{i}(unsigned int value, char *out) {{',
                  '    const char *s; int i;']
        for j,c in enumerate(choices):
            label=pedal_label(c['label'])
            assert len(label.encode('ascii'))<=5
            if j==len(choices)-1: prefix='else'
            else: prefix=('if' if j==0 else 'else if')+f' (value <= {c["to"]}u)'
            lines.append(f'    {prefix} s = {json.dumps(label)};')
        lines += ['    for (i=0; i<7; ++i) { out[i]=s[i]; if (!s[i]) return i; }',
                  '    out[7]=0; return 7;', '}']
    return '\n'.join(lines)
