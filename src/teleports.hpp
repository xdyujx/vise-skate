#pragma once
// 2026-12-10 (user): the pad card's Teleport list. Built-in spots ship in teleports.txt (installed next to the plugin's
// skate data, read only); spots the user saves (X on the Teleport page) go to teleports_user.txt in the same folder and
// can be deleted (B). One spot per line: name|x|y|z|heading_deg ('#' lines are comments).
#include <string>

namespace teleports {
void init(const std::wstring& skate_dir);  // loads both files
int count();                               // built-ins first, then the user's
const char* name(int i);
bool user(int i);                           // deletable
bool get(int i, float pos[3], float& heading_deg);
int add(float x, float y, float z, float heading_deg);  // appends a user spot and saves; returns its index or -1
bool remove(int i);                                      // user spots only; saves
}  // namespace teleports
