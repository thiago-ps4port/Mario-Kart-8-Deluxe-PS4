// Who plays. The host's controllers (host_input_pad: on the PS4 one for each signed-in user, the one who started the
// program first) become the players 1 to 4 the services show the program (services_hid.c), and the screen that asks for
// a controller that is missing (the program's controller screen: services_applet.c opens it, gfx/overlay.c draws it).
//
// One plays until the program's controller screen asks for more: many programs let any controller move their only figure,
// and somebody who is signed in too must not disturb. Player 1 is the first controller. While that one is away, another
// takes its place when a button of it is pressed, and gives it back when the first one returns. With more players the
// program is told the truth about each: a player who loses the controller keeps the place, and only a controller that
// nobody plays with can take it.
#pragma once
#include <stdint.h>

#include "services_host.h"

#define PLAYERS_MAX 4   // as many users can be signed in to a PS4

// The hid sampling thread, every tick: the players' controllers now.
void players_read(HostPad pad[PLAYERS_MAX]);
// The same thread, once the quick menu has taken what is its own of player 1's: while the screen is open, and until the
// buttons are released after it, the program sees nothing pressed.
void players_screen(HostPad pad[PLAYERS_MAX], uint64_t now);

typedef struct {
    int least, most;                    // players
    char text[PLAYERS_MAX][0x81];       // the program's words for each ("": none)
} PlayersAsk;
// The program asks for controllers. The number of players when enough are there, or -1: the screen is open, and done gets
// the number later, or 0 when the player closed it (called on the hid sampling thread).
int players_ask(const PlayersAsk *ask, void (*done)(void *ctx, int players), void *ctx);
int players_ask_end(void *ctx);         // closes the screen of ctx and returns 1, if it is open: done is not called then

typedef struct {
    float alpha;                        // 0: nothing to draw
    PlayersAsk ask;
    uint8_t there[PLAYERS_MAX];
    char who[PLAYERS_MAX][24];          // the user's name ("": not known)
    int confirm_circle;                 // host_input_confirm_is_circle
} PlayersView;
int players_view(PlayersView *v);       // a snapshot for drawing (any thread): 1 when there is something to draw
int players_moving(void);               // the screen fades in or out
uint32_t players_generation(void);      // changes with who is there, and when the screen opens and closes
void players_line(int player, char *out, size_t n);   // for the quick menu: whose controller player 0.. has
