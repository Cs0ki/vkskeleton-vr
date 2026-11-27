/* View-matrix helpers of the game module:
 *   gcc -w -Ivkskeleton/src -o /tmp/test_view tests/test_view.c -lm && /tmp/test_view */
#include "../game/vkvr_game.c"
#include "../game/vkvr_weapons.c"
#include <assert.h>
int main(void)
{
    /* angles 20 pitch, 135 yaw, 10 roll -> AngleVectors like vkx_view */
    float a[3] = {20, 135, 10}, fru[9], org[3] = {100, -50, 30}, v[16], vi[16], id[16];
    float sp = sinf(a[0] * M_PI / 180), cp = cosf(a[0] * M_PI / 180);
    float sy = sinf(a[1] * M_PI / 180), cy = cosf(a[1] * M_PI / 180);
    float sr = sinf(a[2] * M_PI / 180), cr = cosf(a[2] * M_PI / 180);
    float f[9] = {cp * cy, cp * sy, -sp, -sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy,
                  -sr * cp, cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
    int i;
    memcpy(fru, f, sizeof(f));
    view_matrix(org, fru, 0, v);
    view_matrix(org, fru, 1, vi);
    mul4(v, vi, id);
    for (i = 0; i < 16; i++)
        assert(fabsf(id[i] - (i % 5 == 0)) < 1e-4f);
    /* a point straight ahead lands on -Z in eye space */
    {
        float w[4] = {org[0] + 10 * f[0], org[1] + 10 * f[1], org[2] + 10 * f[2], 1}, e[3];
        for (i = 0; i < 3; i++)
            e[i] = v[i] * w[0] + v[4 + i] * w[1] + v[8 + i] * w[2] + v[12 + i];
        assert(fabsf(e[0]) < 1e-3f && fabsf(e[1]) < 1e-3f && fabsf(e[2] + 10) < 1e-3f);
    }
    puts("view ok");
    return 0;
}
