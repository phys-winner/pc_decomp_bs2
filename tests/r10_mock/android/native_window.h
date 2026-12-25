#pragma once
struct ANativeWindow;
typedef struct ANativeWindow ANativeWindow;
int ANativeWindow_getWidth(ANativeWindow *);
int ANativeWindow_getHeight(ANativeWindow *);
void ANativeWindow_release(ANativeWindow *);
