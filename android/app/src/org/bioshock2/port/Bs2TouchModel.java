package org.bioshock2.port;

/** PC-only touch mapping. No guest addresses or Android dependencies. */
final class Bs2TouchModel {
    interface Sink {
        void submit(float x,float y,float dx,float dy,int held);
        void select(int category,int slot);
        void preset(int preset);
    }
    static final int MOVE=-1, LOOK=-2, WEAPON=-3, PLASMID=-4, SWIPE=-5, PRESET=-6;
    static final String[] NAMES={"Classic","Swipe wheel","Left handed"};
    static final class Button {
        final int preset,action; final String label; final float x,y,r;
        Button(int p,String l,int a,float x,float y,float r) {
            preset=p;label=l;action=a;this.x=x;this.y=y;this.r=r;
        }
    }
    // Single layout table: centre in viewport fractions; radius in viewport-height fractions.
    static final Button[] TABLE={
        new Button(0,"Move",MOVE,.10f,.73f,.125f),
        new Button(0,"Look",LOOK,.76f,.73f,.125f),
        new Button(0,"Weapon fire",1,.92f,.50f,.075f),
        new Button(0,"Plasmid fire",2,.08f,.42f,.075f),
        new Button(0,"Weapon",WEAPON,.91f,.25f,.065f),
        new Button(0,"Plasmid",PLASMID,.20f,.35f,.065f),
        new Button(0,"Jump",4,.93f,.77f,.06f),
        new Button(0,"Use",16,.62f,.83f,.055f),
        new Button(0,"Reload",8388608,.62f,.62f,.055f),
        new Button(0,"Crouch",8,.91f,.93f,.05f),
        new Button(0,"Heal",16777216,.29f,.83f,.05f),
        new Button(0,"Hack",33554432,.39f,.83f,.05f),
        new Button(0,"Pause",128,.05f,.09f,.05f),
        new Button(0,"Preset",PRESET,.50f,.09f,.055f),
        new Button(1,"Move",MOVE,.10f,.73f,.125f),
        new Button(1,"Look",LOOK,.76f,.73f,.125f),
        new Button(1,"Weapon fire",1,.92f,.50f,.075f),
        new Button(1,"Plasmid fire",2,.08f,.42f,.075f),
        new Button(1,"Swipe wheel",SWIPE,.88f,.25f,.07f),
        new Button(1,"Jump",4,.93f,.77f,.06f),
        new Button(1,"Use",16,.62f,.83f,.055f),
        new Button(1,"Reload",8388608,.62f,.62f,.055f),
        new Button(1,"Crouch",8,.91f,.93f,.05f),
        new Button(1,"Heal",16777216,.29f,.83f,.05f),
        new Button(1,"Hack",33554432,.39f,.83f,.05f),
        new Button(1,"Pause",128,.05f,.09f,.05f),
        new Button(1,"Preset",PRESET,.50f,.09f,.055f),
        new Button(2,"Move",MOVE,.90f,.73f,.125f),
        new Button(2,"Look",LOOK,.24f,.73f,.125f),
        new Button(2,"Weapon fire",1,.08f,.50f,.075f),
        new Button(2,"Plasmid fire",2,.92f,.42f,.075f),
        new Button(2,"Weapon",WEAPON,.09f,.25f,.065f),
        new Button(2,"Plasmid",PLASMID,.80f,.35f,.065f),
        new Button(2,"Jump",4,.07f,.77f,.06f),
        new Button(2,"Use",16,.38f,.83f,.055f),
        new Button(2,"Reload",8388608,.38f,.62f,.055f),
        new Button(2,"Crouch",8,.09f,.93f,.05f),
        new Button(2,"Heal",16777216,.71f,.83f,.05f),
        new Button(2,"Hack",33554432,.61f,.83f,.05f),
        new Button(2,"Pause",128,.95f,.09f,.05f),
        new Button(2,"Preset",PRESET,.50f,.09f,.055f)
    };
    private final Sink sink;
    private final int[] ids=new int[10];
    private final Button[] buttons=new Button[10];
    private final float[] xs=new float[10],ys=new float[10],ox=new float[10],oy=new float[10];
    private final long[] times=new long[10];
    int preset,wheel=-1,category=-1,slot=-1;
    float wheelX,wheelY,width=2424,height=1080;
    private long lastTick;
    private int pulse;
    Bs2TouchModel(Sink sink) { this.sink=sink; java.util.Arrays.fill(ids,-1); }
    void size(float w,float h) { width=Math.max(1,w);height=Math.max(1,h); }
    void configure(int p) { cancel();preset=Math.max(0,Math.min(2,p)); }
    private int find(int id) { for(int i=0;i<10;i++)if(ids[i]==id)return i;return -1; }
    void down(int id,float x,float y,long now) {
        if(id<0||find(id)>=0)return;
        int i=find(-1);if(i<0)return;
        Button hit=null;
        for(Button b:TABLE)if(b.preset==preset&&Math.hypot(x-b.x*width,y-b.y*height)<=b.r*height){hit=b;break;}
        if(hit==null)return;
        for(int j=0;j<10;j++)if(ids[j]>=0&&buttons[j]==hit)return;
        if(hit.action<=WEAPON&&hit.action>=SWIPE) {
            if(wheel>=0)return;
            wheel=i;category=-1;slot=-1;wheelX=x;wheelY=y;
        }
        ids[i]=id;buttons[i]=hit;xs[i]=ox[i]=x;ys[i]=oy[i]=y;times[i]=now;
        tick(now);
    }
    void move(int id,float x,float y,long now) {
        int i=find(id);if(i<0)return;xs[i]=x;ys[i]=y;
        if(i==wheel) {
            if(category<0&&buttons[i].action==SWIPE&&Math.abs(y-oy[i])>=height*.035f) {
                category=y<oy[i]?0:1;wheelX=x;wheelY=y;
            }
            choose();
        }
        tick(now);
    }
    private void choose() {
        if(category<0)return;
        float dx=xs[wheel]-wheelX,dy=ys[wheel]-wheelY;
        slot=Math.hypot(dx,dy)<height*.04f?-1:
            ((int)Math.floor((Math.atan2(dx,-dy)+Math.PI/8+Math.PI*2)/(Math.PI/4)))%8;
    }
    void up(int id,float x,float y,long now) {
        int i=find(id);if(i<0)return;move(id,x,y,now);
        int a=buttons[i].action;
        if(i==wheel) {
            if(category>=0&&slot>=0)sink.select(category,slot);
            else if(category<0&&a!=SWIPE) {
                // c: tap cycles; hold opens the eight-slot wheel.
                pulse=a==WEAPON?64:1024;tick(now);pulse=0;
            }
            wheel=category=slot=-1;
        }
        ids[i]=-1;buttons[i]=null;
        if(a==PRESET){cancel();preset=(preset+1)%3;sink.preset(preset);}
        tick(now);
    }
    void tick(long now) {
        float dt=lastTick==0?0:Math.min(.05f,Math.max(0,(now-lastTick)/1000f));lastTick=now;
        if(wheel>=0&&category<0&&buttons[wheel].action!=SWIPE&&now-times[wheel]>=300) {
            category=buttons[wheel].action==WEAPON?0:1;choose();
        }
        float mx=0,my=0,dx=0,dy=0;int held=pulse;
        for(int i=0;i<10;i++)if(ids[i]>=0) {
            Button b=buttons[i];
            float ax=(xs[i]-b.x*width)/(b.r*height),ay=(ys[i]-b.y*height)/(b.r*height);
            float len=(float)Math.hypot(ax,ay),gain=len<.15f?0:Math.min(1,len)/len;
            if(b.action==MOVE){mx=ax*gain;my=-ay*gain;}
            else if(b.action==LOOK&&category<0){dx=ax*gain*450*dt;dy=ay*gain*450*dt;}
            else if(b.action>0)held|=b.action;
        }
        sink.submit(mx,my,dx,dy,held);
    }
    void cancel() {
        java.util.Arrays.fill(ids,-1);java.util.Arrays.fill(buttons,null);
        wheel=category=slot=-1;lastTick=0;pulse=0;sink.submit(0,0,0,0,0);
    }
}
