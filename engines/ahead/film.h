// engines/ahead/film.h: a film's pictures one after another, as small as the network sees them, from any place of it. FFmpeg reads and decodes, on the graphics card where it can.
#pragma once
#include <memory>
#include <string>
#include "../../logic/picture/ahead_read.h"

namespace pm::ahead {

class FilmReader {
public:
    enum class Opened { Yes, Refused, Failed };   // Refused: a film it does not read, and never will (no file, no video, colours it does not know)
    FilmReader();
    ~FilmReader();
    FilmReader(const FilmReader&) = delete;
    Opened Open(const std::wstring& path, uint64_t card);   // card: the LUID of the player's graphics card
    const Film& TheFilm() const;
    int VideoStream() const;
    bool Seek(int64_t t);        // to the last key picture at or before it
    Got Read(Small& out);
    std::string Why() const;     // how it reads, or why it does not. Never a path or a title
    bool OnCard() const;
    struct Took { double fileMs = 0, cardMs = 0; };
    Took Waited() const;         // all its waiting so far: for the file's bytes, and for the card to hand back small pictures

private:
    struct Body;
    std::unique_ptr<Body> b_;
};
bool LoadFfmpeg(std::string& why);   // before any other call: FFmpeg's libraries by their whole path

}  // namespace pm::ahead
