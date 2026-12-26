#include "opengl_grid_oracle.h"

static Boolean probe_grid(ConnectionID connection, TbLog *journal, AGLContext context,
                          FnAglSwapBuffers swap, FnGlBegin begin, FnGlEnd end,
                          void (*vertex)(GLfloat, GLfloat), Color3f color)
{
    FnGlEnable enable = NULL;
    FnGlBindTexture bind = NULL;
    FnGlTexImage2D image = NULL;
    FnGlTexParameteri param = NULL;
    FnGlGetError error = NULL;
#define GRID_BIND(symbol, fn) agl_find_tvector(connection, "\p" #symbol, (void **)&fn)
    if (!GRID_BIND(glEnable, enable) || !GRID_BIND(glBindTexture, bind) ||
        !GRID_BIND(glTexImage2D, image) || !GRID_BIND(glTexParameteri, param) ||
        !GRID_BIND(glGetError, error))
        return false;
#undef GRID_BIND

    enable(GL_TEXTURE_2D);
    color(1, 1, 1);
    for (unsigned i = 0; i < grid_textures; ++i) {
        const unsigned char rgba[] = {16 + 32 * (i % 8), 16 + 32 * (i / 8 % 8),
                                      16 + 32 * (i / 64), 255};
        bind(GL_TEXTURE_2D, i + 1);
        image(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        param(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    for (unsigned frame = 0; frame < 2; ++frame) {
        unsigned texture = frame ? 53 : 0;
        for (unsigned i = 0; i < grid_draws; ++i) {
            const GLfloat x = (int)(i % 16) / 8.0f - 1;
            const GLfloat y = 1 - (int)(i / 16 % 16) / 8.0f;
            const GLfloat d = 0.125f;
            bind(GL_TEXTURE_2D, texture + 1);
            texture = (texture + 1) % grid_textures;
            begin(GL_TRIANGLES);
            vertex(x, y); vertex(x, y-d); vertex(x+d, y-d);
            vertex(x, y); vertex(x+d, y-d); vertex(x+d, y);
            end();
        }
        swap(context);
        const GLenum err = error();
        unsigned bad = 0;
        for (unsigned i = 0; i < grid_cells; ++i) {
            RGBColor rgb = {0, 0, 0};
            GetCPixel(8 * (i % 16) + 4, 8 * (i / 16) + 4, &rgb);
            if (!grid_matches(frame, i, rgb.red >> 8, rgb.green >> 8, rgb.blue >> 8))
                ++bad;
        }
        tb_log_line(journal, "grid frame=%u draws=%u cells=%u bad=%u error=%lx",
                    frame, grid_draws, grid_cells, bad, (unsigned long)err);
        if (bad || err)
            return false;
    }
    return true;
}
