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
    /* no two items overlap, for any count: centres further apart than an
     * item's width side by side, or its height between rings */
    for (n = 1; n <= VKVR_WHEEL_MAX; n++) {
        int j;
        for (k = 0; k < n; k++)
            for (j = k + 1; j < n; j++) {
                float x0, y0, x1, y1;
                wheel_item_pos(k, n, &x0, &y0);
                wheel_item_pos(j, n, &x1, &y1);
                assert(fabsf(x1 - x0) > ITEM_W_M ||
                       fabsf(y1 - y0) > ITEM_W_M * CELL_H / CELL_W);
            }
    }
    {   /* 32 items: 7 + 14 + 11, the outer ring the furthest out */
        float x, y;
        wheel_item_pos(31, 32, &x, &y);
        assert(hypotf(x, y) > 0.3f);
        wheel_item_pos(6, 32, &x, &y);
        assert(hypotf(x, y) < 0.15f);
    }
    puts("wheel ok");
    return 0;
}
