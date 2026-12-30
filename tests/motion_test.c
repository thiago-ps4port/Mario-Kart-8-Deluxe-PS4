// A controller's motion (runtime/motion.c) on one that is turned, tipped and shaken by numbers: what a program reads of it.
// tests/test_pad.py builds and runs it.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "motion.h"

#define DT 0.005f
static int g_bad;
static MotionState S;
static double g_room[3][3];   // the true rows: the controller's axes in the room

static void want(int yes, const char *what) {
    if (!yes) printf("    %s\n", what), g_bad = 1;
}
static void says(const char *name) { printf("%s %s\n", g_bad ? "bad" : "ok", name), g_bad = 0; }
static void flat(void) { memset(g_room, 0, sizeof g_room), g_room[0][0] = g_room[1][1] = g_room[2][2] = 1; }

// Turns the true controller about its own axes (in turns a second) and gives the sensors' word for it to the runtime:
// the first-order rotation, 100 to a sample, so that this shares no formula with motion.c.
static void turn(Motion *m, const float rate[3], const float error[3], float seconds, int quiet) {
    for (int n = (int)lroundf(seconds / DT); n--;) {
        for (int k = 0; k < 100; k++) {
            const double h = DT / 100 * 6.283185307179586, w[3] = {rate[0] * h, rate[1] * h, rate[2] * h};
            double old[3][3];
            memcpy(old, g_room, sizeof old);
            for (int a = 0; a < 3; a++)   // axis a moves by w x axis a, w in the controller's axes: sum of the others
                for (int c = 0; c < 3; c++)
                    g_room[a][c] += w[(a + 2) % 3] * old[(a + 1) % 3][c] - w[(a + 1) % 3] * old[(a + 2) % 3][c];
        }
        const float acc[3] = {-(float)g_room[0][2], -(float)g_room[1][2], -(float)g_room[2][2]};
        const float gyro[3] = {rate[0] + error[0], rate[1] + error[1], rate[2] + error[2]};
        motion_step(m, acc, gyro, DT, quiet, &S);
    }
}
static double off(void) {   // the farthest number of the direction from the truth
    double d = 0;
    for (int i = 0; i < 9; i++) d = fmax(d, fabs(S.direction[i] - g_room[i / 3][i % 3]));
    return d;
}
static int near(float a, float b, float by) { return fabsf(a - b) <= by; }

int main(void) {
    const float none[3] = {0};
    Motion m = {0};
    motion_none(&m, &S);
    want(S.acc[2] == -1 && !S.gyro[0] && S.direction[0] == 1 && S.direction[4] == 1 && S.direction[8] == 1, "none");
    want(motion_still(&m), "none is still");
    flat(), turn(&m, none, none, 1, 0);
    want(S.acc[2] == -1 && off() < 1e-4 && motion_still(&m), "flat on a table");
    says("still");

    turn(&m, (float[]){0, 0, .25f}, none, 1, 0);           // a quarter to the left: its right side points away
    want(near(S.direction[1], 1, .01f) && off() < .01 && near(S.angle[2], .25f, .002f) && !motion_still(&m), "to the left");
    turn(&m, (float[]){0, 0, -.25f}, none, 1, 0);
    want(near(S.direction[0], 1, .01f) && off() < .01 && near(S.angle[2], 0, .002f), "and back");
    turn(&m, (float[]){.125f, 0, 0}, none, 1, 0);          // its front up by an eighth: gravity pulls at its back
    want(near(S.acc[1], -.7071f, .01f) && near(S.direction[5], .7071f, .01f) && off() < .01, "front up");
    flat(), memset(&m, 0, sizeof m);
    turn(&m, (float[]){0, .125f, 0}, none, 1, 0);          // its right side down
    want(near(S.acc[0], .7071f, .01f) && near(S.direction[2], -.7071f, .01f) && off() < .01, "right side down");
    turn(&m, (float[]){.7f, -.4f, .9f}, none, 3, 0), turn(&m, (float[]){-1.1f, .3f, .2f}, none, 2, 0);
    want(off() < .02, "any way");
    says("turns");

    // picked up tilted: the tilt is right at once, whichever way
    for (int k = 0; k < 6; k++) {
        const float way[6][3] = {{.1f, 0, 0}, {-.2f, .1f, 0}, {0, .4f, 0}, {.5f, 0, 0}, {0, .5f, 0}, {.3f, .3f, 0}};
        Motion other = {0}, now = {0};
        flat(), turn(&other, way[k], none, 1, 0), turn(&now, none, none, DT, 0);
        want(near(S.direction[2], (float)g_room[0][2], .01f) && near(S.direction[5], (float)g_room[1][2], .01f) &&
             near(S.direction[8], (float)g_room[2][2], .01f), "tilt");
    }
    says("tilt");

    const float error[3] = {.003f, -.002f, .003f};         // a gyroscope a degree a second off, as they are
    flat(), memset(&m, 0, sizeof m);
    turn(&m, none, error, 6, 0);
    const float before = S.angle[2];
    turn(&m, none, error, 60, 0);
    want(near(S.angle[2], before, .002f), "the heading stands still on a table");
    turn(&m, (float[]){.3f, .1f, -.2f}, error, 10, 0);
    want(off() < .03, "and is right in the hand");
    says("drift");

    const float shake[3] = {0, -1.5f, 2}, spin[3] = {.5f, 0, 0};   // passed on as it is measured; no wrong tilt from it
    flat(), memset(&m, 0, sizeof m), turn(&m, none, none, 1, 0);
    motion_step(&m, shake, spin, DT, 0, &S);
    want(!memcmp(S.acc, shake, sizeof shake) && S.gyro[0] == .5f && !motion_still(&m), "shaken");
    motion_step(&m, shake, spin, DT, 1, &S);
    want(near(S.acc[2], -1, .001f) && !S.gyro[0], "but not under the menu");
    motion_step(&m, (float[]){0, 0, -1}, none, 3, 0, &S);
    want(near(S.direction[8], 1, .001f), "a pause");
    says("shake");
    return 0;
}
