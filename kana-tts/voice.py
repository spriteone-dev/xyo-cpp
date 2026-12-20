"""Kana Pod • CC0-1.0. Generate morae without recordings or models."""
import io
import wave
import numpy as np

RATE = 22050
FORM = dict(a=(800,1250,2750), i=(300,2360,3100), u=(370,1380,2520),
            e=(505,1950,2750), o=(480,880,2550), N=(255,1050,2100))


def inventory():
    units = {}
    for c, row in zip(['','k','g','s','z','t','d','n','h','b','p','m','r','y','w'],
                      'あいうえお かきくけこ がぎぐげご さしすせそ ざじずぜぞ たちつてと だぢづでど なにぬねの はひふへほ ばびぶべぼ ぱぴぷぺぽ まみむめも らりるれろ や-ゆ-よ わゐ-ゑを'.split()):
        for k,v in zip(row,'aiueo'):
            if k!='-': units[k]=(c,v)
    for k,c in zip('しじぢちつづふひを',['sh','j','j','ch','ts','z','f','hy','']):
        units[k]=(c,units[k][1])
    units['ゔ']=('v','u')
    units['ん']=('', 'N')
    for k,c in zip('きぎしじぢちにひびぴみり','ky gy sh j j ch ny hy by py my ry'.split()):
        for tail,v in zip('ゃゅょぇ','auoe'): units[k+tail]=(c,v)
    for base,c in zip('ふゔつうくぐ','f v ts w kw gw'.split()):
        for tail,v in zip('ぁぃぇぉ','aieo'): units[base+tail]=(c,v)
    units.update({'てぃ':('t','i'),'でぃ':('d','i'),'とぅ':('t','u'),'どぅ':('d','u'),'いぇ':('y','e'),'てゅ':('ty','u'),'でゅ':('dy','u')})
    return units


def synth(c,v):
    # Time-varying spectral envelope sampled at the harmonics of the glottal source.
    root = c[0:1]
    stop = root in ('k','g','t','d','p','b') or c=='ch'
    nasal = root in ('m','n')
    fric = c in ('sh','ch','ts','s','z','j','v','f','h','hy')
    voiced = root in ('g','d','b','z','j','v')
    onset = .069 if fric else .046 if nasal else .033 if stop or root=='r' else 0
    t = np.arange(round(RATE*(.154+.4*onset)))/RATE
    def ramp(x):
        x=np.clip(x,0,1)
        return x*x*(3-2*x)
    lead = 'i' if c.endswith('y') or c in ('sh','j','ch') else 'u' if c.endswith('w') else None
    start = FORM[lead] if lead else (300,1750,2600) if root in ('n','t','d','r','s','z') else (320,850,2300) if root in ('p','b','m','f','v') else (335,1940,2400) if stop else FORM[v]
    blend=ramp((t-onset+.006)/(.062 if lead else .034))
    phase=2*np.pi*np.cumsum(165+9*np.sin(22*t)-38*t)/RATE
    formants=[a+(b-a)*blend for a,b in zip(start,FORM[v])]
    sig=np.zeros_like(t)
    for n in range(1,30):
        f=n*170
        amp=.27/n + sum(gain/(1+((f-fc)/bw)**2) for gain,bw,fc in zip((1,.57,.23),(105,120,165),formants))
        sig+=amp*np.sin(n*phase+.11*n*n)
    sig*=ramp((t-onset+.009)/.018)
    if nasal or voiced or root=='r':
        hum=np.sin(phase)+.66*np.sin(2*phase)+.14*np.sin(5*phase)
        sig+=hum*(.64 if nasal else .31)*(1-ramp((t-onset+.011)/.014))
    if stop or fric:
        rng=np.random.default_rng(41+sum(map(ord,c+v)))
        freq=np.fft.rfftfreq(len(t),1/RATE)
        center={'sh':3400,'ch':3400,'j':3400,'s':6100,'ts':6100,'z':5500,'h':1450,'hy':2800,'f':1900,'v':1700,'k':2500,'g':2200,'t':4900,'d':4200}.get(c,1250)
        noise=np.fft.irfft(np.fft.rfft(rng.normal(size=len(t)))*np.exp(-.5*((freq-center)/(center*.32+220))**2),len(t))
        attack=.015 if stop else .002
        env=ramp((t-attack)/.003)*(1-ramp((t-onset+.012)/.022))
        if not fric: env*=np.exp(-np.maximum(t-attack,0)/.009)
        sig+=noise/noise.std()*env*(.25 if voiced else .39 if fric else .55)
    sig*=ramp(t/.006)*ramp((t[-1]-t)/.021)
    return np.tanh(sig*.72)*(.56 if v=='N' else .83)


def wav(samples):
    buf=io.BytesIO()
    with wave.open(buf,'wb') as out:
        out.setparams((1,2,RATE,0,'NONE','NONE'))
        out.writeframes((samples*32767).astype('<i2').tobytes())
    return buf.getvalue()
