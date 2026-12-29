// rows.h: the rows of a test program for the Mac's hosts (apple_stand_test, iina_film_test): ROW(holds, what it saw), Until, and RowsEnd, whose number main returns
#pragma once
#include <chrono>
#include <cstdio>
#include <thread>

inline int rows = 0, bad = 0;
#define ROW(ok, ...) do { ++rows; if (!(ok)) { ++bad; std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); } } while (0)
template <class Ok> bool Until(Ok&& ok) { for (int i = 0; i < 4000 && !ok(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5)); return ok(); }   // twenty seconds: only a full PC needs more than a few looks
inline int RowsEnd(const char* test) { std::printf("%s: %d of %d rows pass\n", test, rows - bad, rows); return bad ? 1 : 0; }
