/* The picture while the game loads (splash.c). */
#ifndef P2_SPLASH_H
#define P2_SPLASH_H

void splash_show(const char *picture);
int splash_is_up(void);
void splash_end(void);
/* Shows the text alone until a button is pressed. Lines are broken where they are too long. */
void message_show(const char *text);

#endif
