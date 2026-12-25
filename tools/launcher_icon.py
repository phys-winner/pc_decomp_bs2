# Launcher icon of BioShock 2: writes the vector drawables into <out> (style: launcher/docs/ICONS.md). Geometry in dp, centre (54,54).
import sys,os
out=sys.argv[1]
def circle(x,y,r): return f"M{x-r:g},{y:g} a{r:g},{r:g} 0 1,0 {2*r:g},0 a{r:g},{r:g} 0 1,0 {-2*r:g},0 Z"
def rect(x,y,w,h): return f"M{x:g},{y:g} h{w:g} v{h:g} h{-w:g} Z"
dome="M31,64 L31,49 C31,36 41,27.5 54,27.5 C67,27.5 77,36 77,49 L77,64 C77,67 75.5,69 73,69 L35,69 C32.5,69 31,67 31,64 Z"
shade="M54,27.5 C67,27.5 77,36 77,49 L77,64 C77,67 75.5,69 73,69 L64,69 C69.5,63.5 72,57 72,49.5 C72,39 65,30.5 54,27.5 Z"
knob="M50,22.5 h8 v6 h-8 Z"; collar="M35,70.5 L73,70.5 L76.5,77 L31.5,77 Z"
ports=circle(28.6,51,4.6)+" "+circle(79.4,51,4.6)
ring=circle(54,49.5,16.5); glass=circle(54,49.5,12.2); bars=rect(47.9,37.6,3.4,23.8)+" "+rect(56.7,37.6,3.4,23.8)
bolts=" ".join(circle(x,73.8,1.5) for x in (39,49,59,69))
HEAD='<?xml version="1.0" encoding="utf-8"?>\n<vector xmlns:android="http://schemas.android.com/apk/res/android"%s\n    android:width="108dp" android:height="108dp"\n    android:viewportWidth="108" android:viewportHeight="108">\n'
def path(d,c=None,even=False,grad=None):
    e=' android:fillType="evenOdd"' if even else ''
    if grad:
        x,y,r,a,b,g=grad
        return (f'  <path{e} android:pathData="{d}">\n    <aapt:attr name="android:fillColor">\n      <gradient android:type="radial" android:centerX="{x}" android:centerY="{y}" android:gradientRadius="{r}"\n'
                f'          android:startColor="{a}" android:centerColor="{b}" android:endColor="{g}" />\n    </aapt:attr>\n  </path>\n')
    return f'  <path android:fillColor="{c}"{e}\n      android:pathData="{d}" />\n'
A='\n    xmlns:aapt="http://schemas.android.com/aapt"'
layers={
 'background':[(rect(0,0,108,108),None,(54,46,86,'#FF1D5560','#FF0C2C36','#FF020709'))],
 'foreground':[(ports,'#FF8F6534',None),(knob,'#FF8F6534',None),(dome,'#FFC9985A',None),(shade,'#FFA97A42',None),(collar,'#FFC9985A',None),(bolts,'#FF6B4822',None),
   (ring,'#FFF1DDB3',None),(glass,None,(54,49.5,12.2,'#FFFFF3C4','#FFFFC247','#FFE07A12')),(bars,'#FF3A2410',None)],
}
def write(name,text): open(os.path.join(out,'ic_launcher_%s.xml'%name),'w',encoding='utf8',newline='\n').write(text)
for name,items in layers.items():
    write(name,HEAD%(A if any(i[2] for i in items) else '')+''.join(path(d,c,False,g) for d,c,g in items)+'</vector>\n')
# one colour: the helmet with the glass cut out, the two bars stand in the hole
mono=[(ports+' '+knob+' '+collar,False),(dome+' '+glass,True),(bars,False)]
write('monochrome',HEAD%''+''.join(path(d,'#FFFFFFFF',e) for d,e in mono)+'</vector>\n')
