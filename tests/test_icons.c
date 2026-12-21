/* Run from the Sven Co-op folder:
 *   gcc -w -o /tmp/test_icons tests/test_icons.c && (cd "$SVEN_DIR" && /tmp/test_icons) */
#include "../game/vkvr_weapons.c"
#include "../game/vkvr_haptics.c"
#include "../game/vkvr_hud.c"
#include <assert.h>
static void noop_txfer(void *a, const void *b, void *c, const void *d, void *e, const void *f)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; }
int main(void){
  const char *names[]={"weapon_shotgun","weapon_crowbar","weapon_9mmhandgun","weapon_rpg","weapon_m16","weapon_nonexistent"};
  for(unsigned i=0;i<6;i++){ static struct vkvr_icon ic; memset(&ic,0,sizeof ic);
    int ok=load_txt_sprite(names[i],"weapon",&ic); int lit=0;
    for(unsigned p=0;p<ic.w*ic.h;p++) if(ic.rgba[p*4]|ic.rgba[p*4+1]|ic.rgba[p*4+2]) lit++;
    printf("%-20s ok=%d %ux%u lit=%d\n",names[i],ok,ic.w,ic.h,lit);
    if(i<5) assert(ok && ic.w==170 && ic.h==45 && lit>100 && lit<170*45);
    else assert(!ok);
  }
  { /* Sven WeaponList bytes from a real game log: weapon_9mmhandgun, slot 1 pos 0 id 2 */
    static const unsigned char m[] = {'w','e','a','p','o','n','_','9','m','m','h','a','n','d','g','u','n',0,
      0x0d,0xfa,0,0,0,0xff,0xff,0xff,0xff,0xff,0x01,0x00,0x02,0x00,0x00};
    static unsigned char wd[256 * WEAPON_DATA_SIZE]; /* engine weapon_data_t[] */
    msg_weaponlist("WeaponList", sizeof m, (void *)m);
    assert(weap[2].known && !strcmp(weap[2].name, "weapon_9mmhandgun"));
    assert(weap[2].bucket == 1 && weap[2].pos == 0 && !owned(2));
    real_txfer = noop_txfer;
    wd[2 * WEAPON_DATA_SIZE] = 2;                /* m_iId set: owned */
    wrap_txfer(0, 0, 0, 0, wd, 0);
    assert(owned(2));
    wd[2 * WEAPON_DATA_SIZE] = 0;                /* dropped */
    wrap_txfer(0, 0, 0, 0, wd, 0);
    assert(!owned(2));
    puts("WeaponList ok");
  }
  { /* custom weapon: CustWeapon gives the HUD file's directory; names ignore case */
    static const unsigned char cw[] = {2, 0, 'i','n','s','2','/','m','e','l',0};
    struct vkvr_icon ic;
    msg_custweapon("CustWeapon", sizeof cw, (void *)cw);
    assert(!strcmp(weap[2].dir, "ins2/mel") && !weap[2].icon_state);
    assert(load_txt_sprite("ins2/mel/weapon_ins2kabar", "weapon", &ic) && ic.w);
    assert(load_txt_sprite("weapon_9mmAR", "weapon", &ic) && ic.w);
    puts("custom weapons ok");
  }
  return 0;}
