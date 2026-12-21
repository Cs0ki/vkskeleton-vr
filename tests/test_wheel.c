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
    {   /* over the shoulder: close to the head and behind it */
        XrPosef head = {{0, 0, 0, 1}, {0, 1.6f, 0}};   /* facing -Z */
        XrVector3f back = {0.15f, 1.65f, 0.15f}, front = {0.15f, 1.5f, -0.3f};
        XrVector3f hip = {0.2f, 1.0f, 0.15f}, far = {0.2f, 1.6f, 0.6f};
        XrVector3f side = {0.35f, 1.55f, 0.0f};
        assert(over_shoulder(head, back));
        assert(!over_shoulder(head, front) && !over_shoulder(head, hip));
        assert(!over_shoulder(head, far) && !over_shoulder(head, side));
        /* head turned 90 degrees left (now facing -X): +X is behind */
        head.orientation.y = sinf((float)M_PI / 4), head.orientation.w = cosf((float)M_PI / 4);
        side.x = 0.2f;
        assert(over_shoulder(head, side) && over_shoulder(head, back));
        /* the top of the head is the head lamp's, never the backpack */
        head.orientation.y = 0, head.orientation.w = 1;
        {
            XrVector3f top = {0.0f, 1.75f, 0.08f};
            assert(lamp_spot(head, top) && !over_shoulder(head, top));
        }
    }
    {   /* the backpack: either hand, either shoulder; pulled to the front
         * it is out (VKVR_BTN_PACK: the game opens Sven Co-op's inventory)
         * until let go; its grip never reaches the game */
        XrPosef head = {{0, 0, 0, 1}, {0, 1.6f, 0}};
        XrVector3f lback = {-0.15f, 1.65f, 0.15f}, lfront = {-0.1f, 1.45f, -0.3f};
        XrVector3f rback = {0.15f, 1.65f, 0.15f}, rfront = {0.15f, 1.4f, -0.3f};
        XrVector3f top = {0.0f, 1.75f, 0.05f};
        uint32_t b;
        hand_ok[0] = hand_ok[1] = 1;
        hand_pose[0].orientation.w = hand_pose[1].orientation.w = 1;
        hand_pose[1].position = rfront;
        /* left hand behind the left shoulder takes hold */
        hand_pose[0].position = lback;
        b = backpack_buttons(VKVR_BTN_FLASHLIGHT, head);
        assert(!(b & VKVR_BTN_FLASHLIGHT) && pack_hand == 0 && !wheel_open);
        /* still behind: not open yet; pulled round to the front: open there */
        hand_pose[0].position = (XrVector3f){-0.25f, 1.6f, 0.0f};
        b = backpack_buttons(VKVR_BTN_FLASHLIGHT, head);
        assert(b == 0);
        hand_pose[0].position = lfront;
        b = backpack_buttons(VKVR_BTN_FLASHLIGHT, head);
        assert(b == VKVR_BTN_PACK && !wheel_open);
        assert(backpack_buttons(VKVR_BTN_FLASHLIGHT, head) == VKVR_BTN_PACK);
        /* let go: back on the back */
        b = backpack_buttons(0, head);
        assert(pack_hand < 0 && b == 0);
        /* right hand behind the right shoulder, let go there: nothing */
        hand_pose[1].position = rback;
        b = backpack_buttons(VKVR_BTN_WHEEL, head);
        assert(pack_hand == 1 && !(b & VKVR_BTN_WHEEL));
        b = backpack_buttons(0, head);
        assert(pack_hand < 0 && b == 0);
        /* right hand over the LEFT shoulder works too */
        hand_pose[1].position = lback;
        backpack_buttons(VKVR_BTN_WHEEL, head);
        hand_pose[1].position = rfront;
        assert(backpack_buttons(VKVR_BTN_WHEEL, head) == VKVR_BTN_PACK);
        backpack_buttons(0, head);
        /* grips elsewhere go to the game: right in front (the ring, opened
         * by wheel_update), left on top of the head (the flashlight) */
        hand_pose[0].position = top;
        b = backpack_buttons(VKVR_BTN_WHEEL | VKVR_BTN_FLASHLIGHT, head);
        assert(b == (VKVR_BTN_WHEEL | VKVR_BTN_FLASHLIGHT) && pack_hand < 0);
        backpack_buttons(0, head);
        /* right grip at the right hip: the crowbar while held, also when
         * the hand then comes up to swing; elsewhere low: not the hip */
        hand_pose[1].position = (XrVector3f){0.22f, 0.95f, 0.05f};
        assert(at_hip(head, hand_pose[1].position));
        b = backpack_buttons(VKVR_BTN_WHEEL, head);
        assert(b == VKVR_BTN_MELEE && !wheel_open);
        hand_pose[1].position = rfront;
        assert(backpack_buttons(VKVR_BTN_WHEEL, head) == VKVR_BTN_MELEE);
        assert(backpack_buttons(0, head) == 0);
        assert(backpack_buttons(VKVR_BTN_WHEEL, head) == VKVR_BTN_WHEEL); /* in front */
        backpack_buttons(0, head);
        assert(!at_hip(head, (XrVector3f){-0.22f, 0.95f, 0.05f}));  /* left hip */
        assert(!at_hip(head, (XrVector3f){0.22f, 1.40f, 0.05f}));   /* chest high */
        assert(!at_hip(head, (XrVector3f){0.22f, 0.95f, -0.40f}));  /* out in front */
        /* head turned 90 degrees left (facing -X): the right hip is at -Z */
        {
            XrPosef turned = {{0, 0.7071068f, 0, 0.7071068f}, {0, 1.6f, 0}};
            assert(at_hip(turned, (XrVector3f){0.05f, 0.95f, -0.22f}));
            assert(!at_hip(turned, (XrVector3f){0.22f, 0.95f, 0.05f}));
        }
    }
    {   /* vignette: clear centre, dark edge, stronger levels darker */
        static uint32_t px[VIGNETTE_SIZE * VIGNETTE_SIZE * VIGNETTE_LEVELS];
        int c = VIGNETTE_SIZE / 2, last = VIGNETTE_LEVELS - 1;
        vignette_draw(px);
        assert((px[c * VIGNETTE_SIZE + c] >> 24) == 0);
        assert((px[(size_t)(last * VIGNETTE_SIZE + c) * VIGNETTE_SIZE] >> 24) == 255);
        assert((px[(size_t)c * VIGNETTE_SIZE] >> 24) < 255 / VIGNETTE_LEVELS + 2);
        assert((px[(size_t)c * VIGNETTE_SIZE] & 0xffffff) == 0);
    }
    {   /* menus: the panel ahead of the head, upright; the laser's hit */
        XrPosef head = {{0, 0.3826834f, 0, 0.9238795f}, {1, 1.6f, 2}}; /* 45 deg left */
        XrPosef panel = panel_ahead(head, 1.4f), hand = {{0, 0, 0, 1}, {0, 0, 0}}, dot;
        float uv[2], k = 1.4f * 0.7071068f;
        static uint32_t px[CURSOR_SIZE * CURSOR_SIZE];

        assert(fabsf(panel.position.x - (1 - k)) < 1e-4f && fabsf(panel.position.z - (2 - k)) < 1e-4f);
        assert(fabsf(panel.position.y - 1.6f) < 1e-6f && fabsf(panel.orientation.y - head.orientation.y) < 1e-5f);
        {   /* a pitched head still gives an upright panel */
            XrPosef down = {{-0.2588190f, 0, 0, 0.9659258f}, {0, 1.6f, 0}}; /* 30 deg down */
            XrPosef p2 = panel_ahead(down, 1.0f);
            assert(fabsf(p2.orientation.x) < 1e-6f && fabsf(p2.orientation.w - 1) < 1e-6f);
            assert(fabsf(p2.position.z + 1) < 1e-5f && fabsf(p2.position.y - 1.6f) < 1e-6f);
            /* hand 0.5 m in front of the panel, pointing at it, 0.2 m right
             * and 0.1 m up of its centre: 1.6 x 0.9 m */
            hand.position.x = 0.2f, hand.position.y = 1.7f, hand.position.z = -0.5f;
            assert(panel_hit(p2, 1.6f, 0.9f, hand, uv, &dot));
            assert(fabsf(uv[0] - (0.2f / 1.6f + 0.5f)) < 1e-5f && fabsf(uv[1] - (0.5f - 0.1f / 0.9f)) < 1e-5f);
            assert(fabsf(dot.position.x - 0.2f) < 1e-5f && fabsf(dot.position.z + 0.995f) < 1e-5f);
            /* turned 90 degrees: away from the panel */
            hand.orientation.y = 0.7071068f, hand.orientation.w = 0.7071068f;
            assert(!panel_hit(p2, 1.6f, 0.9f, hand, uv, NULL));
            /* tilted down 20 degrees from 0.5 m: 0.18 m lower */
            hand.orientation.y = 0, hand.orientation.x = -0.1736482f, hand.orientation.w = 0.9848078f;
            assert(panel_hit(p2, 1.6f, 0.9f, hand, uv, NULL));
            assert(fabsf(uv[1] - (0.5f - (0.1f - 0.5f * tanf(20 * M_PI / 180)) / 0.9f)) < 1e-4f);
            /* off the edge */
            hand.orientation.x = 0, hand.orientation.w = 1, hand.position.x = 0.9f;
            assert(!panel_hit(p2, 1.6f, 0.9f, hand, uv, NULL));
            /* behind the panel */
            hand.position.x = 0, hand.position.z = -1.5f;
            assert(!panel_hit(p2, 1.6f, 0.9f, hand, uv, NULL));
        }
        cursor_draw(px);
        assert((px[16 * CURSOR_SIZE + 16] >> 24) == 255 && (px[16 * CURSOR_SIZE + 16] & 0xff) == 255);
        assert(px[0] == 0);
    }
    puts("wheel ok");
    return 0;
}
