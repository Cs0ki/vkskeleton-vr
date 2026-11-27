/* Run from the Sven Co-op folder:
 *   gcc -w -o /tmp/test_icons tests/test_icons.c && (cd "$SVEN_DIR" && /tmp/test_icons) */
#include "../game/vkvr_weapons.c"
#include <assert.h>
int main(void){
  const char *names[]={"weapon_shotgun","weapon_crowbar","weapon_9mmhandgun","weapon_rpg","weapon_m16","weapon_nonexistent"};
  for(unsigned i=0;i<6;i++){ static struct vkvr_icon ic; memset(&ic,0,sizeof ic);
    int ok=load_icon(names[i],&ic); int lit=0;
    for(unsigned p=0;p<ic.w*ic.h;p++) if(ic.rgba[p*4]|ic.rgba[p*4+1]|ic.rgba[p*4+2]) lit++;
    printf("%-20s ok=%d %ux%u lit=%d\n",names[i],ok,ic.w,ic.h,lit);
    if(i<5) assert(ok && ic.w==170 && ic.h==45 && lit>100 && lit<170*45);
    else assert(!ok);
  }
  return 0;}
