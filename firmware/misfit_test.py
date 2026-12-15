# mirror of misfit() in src/flights.cpp: keep in sync. python3 misfit_test.py
from math import *
def km(a,b,c,d):
    x=sin(radians(c-a)/2)**2+cos(radians(a))*cos(radians(c))*sin(radians(d-b)/2)**2
    return 2*6371*asin(sqrt(min(x,1)))
def brg(a,b,c,d):
    y=sin(radians(d-b))*cos(radians(c)); x=cos(radians(a))*sin(radians(c))-sin(radians(a))*cos(radians(c))*cos(radians(d-b))
    return degrees(atan2(y,x))
def misfit(lat,lon,alt,track,o,d):
    fo,td=km(*o,lat,lon),km(lat,lon,*d)
    if fo+td>km(*o,*d)*1.15+150: return "not on the way"
    if alt<15000: return "too low" if min(fo,td)>alt/1000*3*1.852*1.5+30 else None
    off=abs((brg(lat,lon,*d)-track+540)%360-180)
    return "heading" if off>60 else None
LCA,MAN,VIE,DUS,TFS,PRG=(34.875,33.625),(53.354,-2.275),(48.110,16.570),(51.29,6.77),(28.04,-16.57),(50.10,14.26)
assert misfit(48.05,16.45,4000,300,LCA,MAN)             # landing in VIE, labelled LCA>MAN: dropped (too low)
assert misfit(48.4,16.0,36000,120,LCA,MAN)              # cruising south-east on LCA>MAN: dropped (heading)
assert misfit(48.4,16.0,36000,300,LCA,MAN) is None      # cruising north-west on LCA>MAN: kept
assert misfit(48.2,16.4,7450,270,DUS,TFS)               # EWG1NT over Vienna: dropped
assert misfit(48.15,16.4,8000,320,VIE,PRG) is None      # just departed VIE for Prague: kept
assert misfit(48.25,16.2,3000,120,MAN,VIE) is None      # MAN>VIE on approach: kept
print("ok")
