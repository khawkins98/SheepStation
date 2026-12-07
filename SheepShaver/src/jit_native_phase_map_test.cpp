#include "jit_native_phase_map.h"
#include <cassert>
#include <cstring>
int main() {
 NsJitNativePhaseMap<2> m; m.initialize(true); assert(m.armed);
 auto &s=m.start; s.arena(100,600,600,512);
 s.add(100,120,4,2,true); s.add(0,20,8,2,true);
 s.add(200,220,12,3,false); s.add(300,300,16,1,true);
 assert(s.count==1 && s.examined==4 && s.excluded==2 && s.invalid==1);
 s.add(400,420,20,2,true); s.add(500,520,24,2,true);
 assert(s.count==2 && s.overflow && s.rows[0].start==100);
 s.captured=true;s.epoch=1;s.requested_epoch=1;
 m.stop.captured=true; m.stop.epoch=2;
 FILE *f=tmpfile(); assert(f);m.format(f,123,false,2,2,2);rewind(f);
 char text[4096]={}; assert(fread(text,1,sizeof(text)-1,f)>0);fclose(f);
 assert(strstr(text,"\"state\":\"frozen\""));
 assert(strstr(text,"\"overflow\":true"));
 assert(strstr(text,"\"liveCount\":2"));
 m.begin();assert(!m.start.captured && !m.stop.captured && !m.start.count);
 f=tmpfile();assert(f);m.start.captured=true;m.format(f,123,false,2,2,2);rewind(f);
 memset(text,0,sizeof(text));assert(fread(text,1,sizeof(text)-1,f)>0);fclose(f);
 assert(strstr(text,"\"state\":\"active\""));
 assert(strstr(text,"\"start\":100")==nullptr); // No previous-phase owners.
 m.initialize(false);assert(!m.armed && !m.start.captured && !m.stop.captured);
 m.initialize(true);assert(m.armed && !m.start.count);
 auto &v=m.start;v.arena(100,600,500,512);
 v.add(100,120,4,512,true);assert(v.count==1);
 v.add(101,120,4,1,true);v.add(100,121,4,1,true);v.add(100,120,5,1,true);
 v.add(96,120,4,1,true);v.add(480,504,4,1,true);v.add(100,120,4,513,true);
 v.add(100,120,4,0,true);assert(v.invalid==7 && v.count==1);
 puts("native phase map: PASS copied values/reset/exclusion/overflow/output");
}
