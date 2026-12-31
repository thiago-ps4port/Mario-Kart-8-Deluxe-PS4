// The quick menu's words in the player's language (setting menu_language: auto, en, pt or es; auto: the console's).
#pragma once
// The text in that language: `en` itself when the table has none (or the language is English). Any thread.
const char *menu_tr(const char *en);
int host_language(void);   // the console's language: 0 English or another, 1 Portuguese, 2 Spanish (host_input_*.c)
