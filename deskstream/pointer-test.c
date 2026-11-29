/* pointer-test: drive a deskstream-style pointer (same code as deskstream)
 * so captures can show where the cursor lands and what clicks do.
 * Usage (root): pointer-test screen_w screen_h step...
 *   step: X,Y (move)  c (left click)  sN (sleep N seconds) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "input.h"

int main(int argc, char **argv)
{
    if (argc < 4)
        return 2;
    struct input *in = input_open(atoi(argv[1]), atoi(argv[2]));
    if (!in)
        return 1;
    sleep(1); /* let the compositor pick the device up */
    for (int i = 3; i < argc; i++) {
        int x, y;
        if (!strcmp(argv[i], "c")) {
            input_button(in, 0, 1);
            usleep(80000);
            input_button(in, 0, 0);
            printf("click\n");
        } else if (argv[i][0] == 's') {
            sleep(atoi(argv[i] + 1));
        } else if (sscanf(argv[i], "%d,%d", &x, &y) == 2) {
            input_move(in, x, y);
            printf("moved to %d,%d\n", x, y);
        }
        fflush(stdout);
        usleep(300000);
    }
    sleep(1);
    input_close(in);
    return 0;
}
