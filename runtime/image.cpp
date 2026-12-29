// PNG reading and writing (stb), with UTF-8 paths on every system.
#include <SDL3/SDL.h>

#include <cstdint>
#include <string>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

namespace rt {

namespace {
void write_cb(void *ctx, void *data, int size) { SDL_WriteIO(static_cast<SDL_IOStream *>(ctx), data, (size_t)size); }
}  // namespace

bool image_write_png(const std::string &path, int w, int h, const uint8_t *rgba) {
    SDL_IOStream *io = SDL_IOFromFile(path.c_str(), "wb");
    if (!io) return false;
    int ok = stbi_write_png_to_func(write_cb, io, w, h, 4, rgba, w * 4);
    return SDL_CloseIO(io) && ok;
}

uint8_t *image_load(const std::string &path, int &w, int &h) {
    size_t size = 0;
    void *data = SDL_LoadFile(path.c_str(), &size);
    if (!data) return nullptr;
    int n = 0;
    uint8_t *px = stbi_load_from_memory(static_cast<const stbi_uc *>(data), (int)size, &w, &h, &n, 4);
    SDL_free(data);
    return px;
}

void image_free(uint8_t *p) { stbi_image_free(p); }

}  // namespace rt
