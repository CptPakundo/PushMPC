// Module "bit_rate": the video's bits per second from the file's size and length (logic/content/bit_rate.h)
#include "logic_test.h"
#include "../../logic/content/bit_rate.h"

LOGIC_MODULE(bit_rate) {
    using pm::content::FileVideoBits;
    CHECK(FileVideoBits(1e9, 1000) == 7.2e6);
    CHECK(FileVideoBits(0, 1000) == 0 && FileVideoBits(-1, 1000) == 0 && FileVideoBits(1e9, 0) == 0 && FileVideoBits(1e9, 1) == 0);
}
