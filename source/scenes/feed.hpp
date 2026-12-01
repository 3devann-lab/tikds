#pragma once
#include <string>

void Feed_init(void);
void Feed_exit(void);
void Feed_suspend(void);
void Feed_resume(std::string arg);
void Feed_draw(void);

// lets Settings/About keep the video on the top screen
void feed_draw_top_screen();
void feed_set_should_suspend_decoding(bool should_suspend);
void feed_set_linear_filter_enabled(bool enabled);
// forgets cookies of the current session
void feed_clear_session();
