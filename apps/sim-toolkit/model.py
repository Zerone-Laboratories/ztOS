"""Bounded local signal samples. Cell identities and PINs are never saved."""
import json
import os
from pathlib import Path
import time

def number(value, default=-1):
    try: return int(value)
    except (ValueError,TypeError,OverflowError): return default

def rssi_text(value):
    rssi=number(value)
    if not 0 <= rssi <= 31:return 'Indisponibil'
    if rssi==0:return '≤ −113 dBm'
    if rssi==31:return '≥ −51 dBm'
    return f'{-113+2*rssi} dBm'

class SignalHistory:
    LIMIT=720
    def __init__(self,path):
        self.path=Path(path);self.samples=[];self.last_saved=0
        try:
            if self.path.stat().st_size>100000:return
            data=json.loads(self.path.read_text())
            if not isinstance(data,list):return
            for sample in data[-self.LIMIT:]:
                clean=self.clean(sample)
                if clean:self.samples.append(clean)
        except (OSError,ValueError,TypeError):pass
    @staticmethod
    def clean(sample):
        if not isinstance(sample,dict):return None
        stamp=number(sample.get('t'),0);bars=number(sample.get('bars'));rssi=number(sample.get('rssi'),99)
        if stamp<=0 or not 0<=bars<=5 or rssi!=99 and not 0<=rssi<=31:return None
        return {'t':stamp,'bars':bars,'rssi':rssi,'tech':str(sample.get('tech',''))[:8]}
    def append(self,state,now=None):
        now=int(time.time() if now is None else now)
        if self.samples and now-self.samples[-1]['t']<15:return False
        item=self.clean({'t':now,'bars':state.get('bars'),'rssi':state.get('signal_rssi',99),'tech':state.get('tech','')})
        if not item:return False
        self.samples=(self.samples+[item])[-self.LIMIT:]
        return True
    def save(self):
        self.path.parent.mkdir(parents=True,exist_ok=True,mode=0o700)
        self.path.parent.chmod(0o700)
        temporary=self.path.with_suffix('.next')
        fd=os.open(temporary,os.O_WRONLY|os.O_CREAT|os.O_TRUNC,0o600)
        with os.fdopen(fd,'w') as stream:json.dump(self.samples,stream,separators=(',',':'))
        temporary.chmod(0o600);os.replace(temporary,self.path);self.last_saved=time.monotonic()
    def clear(self):
        self.samples=[];self.save()
