#pragma once
#include <cocos2d.h>

// With the setting "save-ui", writes where every button of a screen is, how large it is and which picture of the
// game it shows to a file in the save folder of the mod, together with the sizes of all pictures. The game's own
// editor is saved this way too when it is opened, so that this mod's editor can be measured against it.
void dumpUi(cocos2d::CCNode* screen, char const* name);
