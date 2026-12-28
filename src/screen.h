/* The page of OC MIDI on the printer's touchscreen: the ticked songs and a stop. */
#ifndef OC_MIDI_SCREEN_H
#define OC_MIDI_SCREEN_H
#include <stddef.h>

void screen_start(int port, const char *data, const char *version);
char *screen_get(void);                                     /* JSON, malloc'd: GET and POST of /api/screen */
char *screen_post(const char *body, size_t n, int *status);
void screen_edited(void);                                   /* the songs have changed */
void screen_renamed(const char *from, const char *to);      /* a ticked one stays ticked */

/* in oc_midi.c */
char *midi_files(void);
int midi_moonraker(char *url, size_t sz);
#endif
