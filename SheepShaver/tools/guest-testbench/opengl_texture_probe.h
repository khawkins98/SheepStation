#ifndef SHEEPSTATION_OPENGL_TEXTURE_PROBE_H
#define SHEEPSTATION_OPENGL_TEXTURE_PROBE_H

static Boolean draw_textured_triangle(ConnectionID connection, TbLog *journal, FnGlBegin begin,
                                      FnGlEnd end, Color3f color)
{
    typedef void (*SubImage)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    typedef void (*SetArray)(GLint, GLenum, GLsizei, const void *);
    typedef void (*ArrayElement)(GLint);
    typedef void (*SetClientState)(GLenum);
    typedef void (*LoadMatrix)(const GLfloat *);
    typedef void (*TextureParameterVector)(GLenum, GLenum, const GLfloat *);
    typedef void (*TextureEnvironment)(GLenum, GLenum, GLfloat);
    FnGlEnable enable = NULL;
    FnGlBindTexture bind = NULL;
    FnGlTexImage2D image = NULL;
    SubImage sub_image = NULL;
    SetArray vertex_pointer = NULL, texcoord_pointer = NULL;
    ArrayElement element = NULL;
    SetClientState enable_client = NULL;
    LoadMatrix matrix = NULL;
    TextureParameterVector params = NULL;
    TextureEnvironment environment = NULL;
    FnGlGetError get_error = NULL;

#define GL_PROBE_BIND(symbol, fn) agl_find_tvector(connection, "\p" #symbol, (void **)&fn)
    if (!GL_PROBE_BIND(glEnable, enable) || !GL_PROBE_BIND(glBindTexture, bind) ||
        !GL_PROBE_BIND(glTexImage2D, image) || !GL_PROBE_BIND(glTexSubImage2D, sub_image) ||
        !GL_PROBE_BIND(glVertexPointer, vertex_pointer) || !GL_PROBE_BIND(glTexCoordPointer, texcoord_pointer) ||
        !GL_PROBE_BIND(glArrayElement, element) || !GL_PROBE_BIND(glEnableClientState, enable_client) ||
        !GL_PROBE_BIND(glTexParameterfv, params) || !GL_PROBE_BIND(glTexEnvf, environment) ||
        !GL_PROBE_BIND(glLoadMatrixf, matrix) || !GL_PROBE_BIND(glGetError, get_error)) {
        tb_log_line(journal, "texture-bind=fail");
        return false;
    }
#undef GL_PROBE_BIND

    enum { texture_env = 0x2300, texture_env_mode = 0x2200, vertex_array = 0x8074,
           texcoord_array = 0x8078, gl_float = 0x1406, page_size = 4096 };
    const GLfloat positions[] = {-0.9f, -0.75f, 0.9f, -0.75f, 0.0f, 0.8f};
    const GLfloat texcoords[] = {0, 0, 1, 0, 0.5f, 1};
    const GLfloat identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const GLfloat nearest = GL_NEAREST;
    const unsigned char red[] = {255, 0, 0, 255, 255, 0, 0, 255,
                                 255, 0, 0, 255, 255, 0, 0, 255};
    Ptr allocation = NewPtr(3 * page_size);
    if (!allocation)
        return false;
    uintptr_t page = ((uintptr_t)allocation + page_size) & ~(uintptr_t)(page_size - 1);
    void *guest_positions = (void *)(page - 4);
    void *guest_texels = (void *)(page + page_size - 8);
    memcpy(guest_positions, positions, sizeof(positions));
    // Initial black and the full red update both use a pointer in the ninth
    // stack argument and cross a 4 KiB guest page boundary.
    memset(guest_texels, 0, sizeof(red));
    bind(GL_TEXTURE_2D, 1);
    image(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, guest_texels);
    memcpy(guest_texels, red, sizeof(red));
    sub_image(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, guest_texels);
    params(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &nearest);
    params(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &nearest);
    environment(texture_env, texture_env_mode, GL_MODULATE);
    enable(GL_TEXTURE_2D);
    matrix(identity);
    vertex_pointer(2, gl_float, 0, guest_positions);
    texcoord_pointer(2, gl_float, 0, texcoords);
    enable_client(vertex_array);
    enable_client(texcoord_array);
    color(1.0f, 1.0f, 1.0f);
    begin(GL_TRIANGLES);
    element(0);
    element(1);
    element(2);
    end();
    const GLenum error = get_error();
    tb_log_line(journal, "texture-inputs=cross-page gl-error=%lx", (unsigned long)error);
    DisposePtr(allocation);
    return error == 0;
}

#endif
