/*
 * x48_sdl.h - interface to the SDL front end's key event queue
 * (implemented in x48_sdl.c).
 */
#ifndef X48_SDL_H
#define X48_SDL_H

/* Queue a key event for the emulator thread. Codes: 1..49 = press of
 * button (code - 1), 100..148 = release of button (code - 100).
 * Returns 0, or -1 if the queue is full and the event was dropped. */
int sdl_push_event(unsigned int code);

/* Translate clipboard text into a sequence of button indices (presses
 * only; the caller releases each). Returns how many were written. */
int paste_text_to_buttons(const char *text, int *out, int max);

#endif /* X48_SDL_H */
