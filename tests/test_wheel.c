/* Weapon wheel layout/picking:  gcc -w -o /tmp/test_wheel tests/test_wheel.c \
 *   -lopenxr_loader -lvulkan -lm && /tmp/test_wheel */
#define main bridge_main
#include "../bridge/vkvr_bridge.c"
#undef main
#include <assert.h>
int main(void)
{
    int n, k;
    for (n = 1; n <= VKVR_WHEEL_MAX; n++)
        for (k = 0; k < n; k++) {
            float x, y;
            wheel_item_pos(k, n, &x, &y);
            assert(wheel_pick(x, y, n) == k);              /* on an item */
            assert(wheel_pick(x + 0.01f, y, n) == k);      /* near it */
        }
    assert(wheel_pick(0, 0, 8) == -1);                     /* centre: none */
    {   /* first item at the top, second to the right (clockwise) */
        float x0, y0, x1, y1;
        wheel_item_pos(0, 4, &x0, &y0);
        wheel_item_pos(1, 4, &x1, &y1);
        assert(y0 > 0.1f && fabsf(x0) < 1e-4f && x1 > 0.1f);
    }
    /* 16 items do not overlap: neighbours further apart than an item */
    {
        float x0, y0, x1, y1;
        wheel_item_pos(0, 16, &x0, &y0);
        wheel_item_pos(1, 16, &x1, &y1);
        assert(hypotf(x1 - x0, y1 - y0) > ITEM_W_M);
    }
    puts("wheel ok");
    return 0;
}
