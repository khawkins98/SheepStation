#ifndef SHEEPSTATION_OPENGL_TEXTURE_PROBE_H
#define SHEEPSTATION_OPENGL_TEXTURE_PROBE_H

static const uintptr_t *probe_context_record(ConnectionID connection)
{
    Ptr address = NULL;
    enum { data_symbol = 1 };
    SymClass kind;
    if (FindSymbol(connection, "\pglc_cc", &address, &kind) != noErr ||
        !address || kind != data_symbol)
        return NULL;
    return *(const uintptr_t **)address;
}

static Boolean probe_glu_table(ConnectionID connection, TbLog *journal)
{
    // One context word followed by Apple's sorted OpenGL 1.1 TVector slots.
    // These indexes are from SheepRazor v0.2.2's mkgllib.py record_slots.
    enum { frustum_slot = 96, multiply_slot = 175, translate_slot = 308,
           modelview = 0x1700, projection = 0x1701, texture = 0x1702,
           modelview_matrix = 0x0ba6, projection_matrix = 0x0ba7, texture_matrix = 0x0ba8 };
    typedef void (*Frustum)(uintptr_t, double, double, double, double, double, double);
    typedef void (*Multiply)(uintptr_t, const double *);
    typedef void (*Translate)(uintptr_t, double, double, double);
    typedef void (*LoadMatrix)(const GLfloat *);
    typedef void (*GetFloat)(GLenum, GLfloat *);
    typedef void (*MatrixMode)(GLenum);
    LoadMatrix load = NULL;
    GetFloat get = NULL;
    MatrixMode mode = NULL;

    const uintptr_t *record = probe_context_record(connection);
    if (!record || !agl_find_tvector(connection, "\pglLoadMatrixf", (void **)&load) ||
        !agl_find_tvector(connection, "\pglGetFloatv", (void **)&get) ||
        !agl_find_tvector(connection, "\pglMatrixMode", (void **)&mode)) {
        tb_log_line(journal, "glu-table=bind-fail");
        return false;
    }
    const Frustum frustum = (Frustum)record[1 + frustum_slot];
    const Translate translate = (Translate)record[1 + translate_slot];
    const Multiply multiply = (Multiply)record[1 + multiply_slot];
    const GLfloat identity[] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const double scale[] = {1, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const GLfloat expected[] = {1, 0, 0, 0, 0, 2, 0, 0, 0, 0, -1.5f, -1, 0.25f, -0.5f, 0.5f, 2};
    const GLenum targets[] = {modelview, projection, texture};
    const GLenum queries[] = {modelview_matrix, projection_matrix, texture_matrix};
    Boolean valid = true;
    for (unsigned stack = 0; stack < sizeof(targets) / sizeof(targets[0]); ++stack) {
        GLfloat saved[16] = {0}, restored[16] = {0};
        mode(targets[stack]);
        load(identity);
        frustum(record[0], -1, 1, -1, 1, 1, 5);
        translate(record[0], 0.25, -0.5, -2);
        multiply(record[0], scale);
        get(queries[stack], saved);
        load(identity);
        load(saved);
        get(queries[stack], restored);
        load(identity);
        Boolean match = true;
        for (unsigned i = 0; i < 16; ++i)
            match = match && saved[i] == expected[i] && restored[i] == expected[i];
        tb_log_line(journal, "matrix-roundtrip mode=%04x result=%s", targets[stack], match ? "pass" : "fail");
        valid = valid && match;
    }
    mode(modelview);
    tb_log_line(journal, "glu-table=%s", valid ? "pass" : "fail");
    return valid;
}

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
    typedef void (*TableTexImage2D)(uintptr_t, GLenum, GLint, GLint, GLsizei, GLsizei, GLint,
                                    GLenum, GLenum, const void *);
    enum { tex_image_slot = 301 };
    const uintptr_t *record = probe_context_record(connection);
    if (!record)
        return false;
    const TableTexImage2D image = (TableTexImage2D)record[1 + tex_image_slot];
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
        !GL_PROBE_BIND(glTexSubImage2D, sub_image) ||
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
    // The table's context word shifts both of the upload's last arguments
    // onto the stack. The texels cross a guest page in both upload paths.
    memset(guest_texels, 0, sizeof(red));
    bind(GL_TEXTURE_2D, 1);
    image(record[0], GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, guest_texels);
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

static Boolean probe_indexed_lighting(ConnectionID connection, TbLog *journal, AGLContext context,
                                      FnAglSwapBuffers swap, Color3f color)
{
    typedef void (*SetArray)(GLint, GLenum, GLsizei, const void *);
    typedef void (*SetNormalArray)(GLenum, GLsizei, const void *);
    typedef void (*SetMode)(GLenum);
    typedef void (*LightVector)(GLenum, GLenum, const GLfloat *);
    typedef void (*ModelVector)(GLenum, const GLfloat *);
    typedef void (*ModelInt)(GLenum, GLint);
    typedef void (*DrawArrays)(GLenum, GLint, GLsizei);
    typedef void (*DrawElements)(GLenum, GLsizei, GLenum, const void *);
    typedef void (*LoadMatrix)(const GLfloat *);
    typedef void (*GetFloat)(GLenum, GLfloat *);
    SetArray vertex = NULL;
    SetNormalArray normal = NULL;
    SetMode enable = NULL, disable = NULL, enable_client = NULL, disable_client = NULL;
    LightVector light = NULL, material = NULL;
    ModelVector model = NULL;
    ModelInt model_int = NULL;
    DrawElements draw = NULL;
    DrawArrays draw_arrays = NULL;
    SetMode front_face = NULL;
    LoadMatrix matrix = NULL;
    GetFloat get_float = NULL;
    FnGlGetError get_error = NULL;

#define GL_PROBE_BIND(symbol, fn) agl_find_tvector(connection, "\p" #symbol, (void **)&fn)
    if (!GL_PROBE_BIND(glVertexPointer, vertex) || !GL_PROBE_BIND(glNormalPointer, normal) ||
        !GL_PROBE_BIND(glEnable, enable) || !GL_PROBE_BIND(glDisable, disable) ||
        !GL_PROBE_BIND(glEnableClientState, enable_client) || !GL_PROBE_BIND(glDisableClientState, disable_client) ||
        !GL_PROBE_BIND(glLightfv, light) || !GL_PROBE_BIND(glMaterialfv, material) ||
        !GL_PROBE_BIND(glLightModelfv, model) || !GL_PROBE_BIND(glLightModeli, model_int) ||
        !GL_PROBE_BIND(glDrawElements, draw) || !GL_PROBE_BIND(glDrawArrays, draw_arrays) ||
        !GL_PROBE_BIND(glFrontFace, front_face) || !GL_PROBE_BIND(glLoadMatrixf, matrix) ||
        !GL_PROBE_BIND(glGetFloatv, get_float) || !GL_PROBE_BIND(glGetError, get_error)) {
        tb_log_line(journal, "indexed-lighting=bind-fail");
        return false;
    }
#undef GL_PROBE_BIND

    enum { lighting = 0x0b50, light0 = 0x4000, normalize = 0x0ba1, modelview_matrix = 0x0ba6,
           model_ambient = 0x0b53, two_sided = 0x0b52, ambient = 0x1200, diffuse = 0x1201,
           position = 0x1203, front = 0x0404, back = 0x0405, cw = 0x0900, ccw = 0x0901,
           vertex_array = 0x8074,
           normal_array = 0x8075, gl_float = 0x1406, unsigned_short = 0x1403, page_size = 4096 };
    const GLfloat scale[] = {2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const GLfloat vertices[] = {-0.44f, -0.75f, -0.07f, -0.75f, -0.25f, -0.10f,
                                -0.44f, 0.10f, -0.07f, 0.10f, -0.25f, 0.75f};
    const GLfloat normals[] = {1, 0, 1, 1, 0, 1, 1, 0, 1, -1, 0, -1, -1, 0, -1, -1, 0, -1};
    const uint16_t indices[] = {0, 1, 2, 3, 5, 4};
    const GLfloat light_direction[] = {0, 0, 1, 0};
    const GLfloat black[] = {0, 0, 0, 1}, red[] = {1, 0, 0, 1},
                  green[] = {0, 1, 0, 1}, blue[] = {0, 0, 1, 1};
    Ptr allocation = NewPtr(3 * page_size);
    if (!allocation)
        return false;
    uintptr_t page = ((uintptr_t)allocation + page_size) & ~(uintptr_t)(page_size - 1);
    void *guest_indices = (void *)(page - 4);
    GLfloat *guest_matrix = (GLfloat *)(page + page_size - 16);
    memcpy(guest_indices, indices, sizeof(indices));
    memset(guest_matrix, 0, sizeof(scale));

    model(model_ambient, black);
    model_int(two_sided, 1);
    light(light0, ambient, black);
    light(light0, position, light_direction);
    material(front, diffuse, red);
    material(back, diffuse, green);
    color(0, 0, 1);
    matrix(scale);
    get_float(modelview_matrix, guest_matrix);
    const Boolean matrix_ok = memcmp(guest_matrix, scale, sizeof(scale)) == 0;
    vertex(2, gl_float, 0, vertices);
    normal(gl_float, 0, normals);
    enable_client(vertex_array);
    enable_client(normal_array);
    enable(lighting);
    enable(light0);
    enable(normalize);
    draw(GL_TRIANGLES, 6, unsigned_short, guest_indices);
    swap(context);
    RGBColor front_pixel, back_pixel;
    GetCPixel(32, 90, &front_pixel);
    GetCPixel(32, 38, &back_pixel);
    // The upper triangle is counterclockwise in array order. Flip which
    // winding faces front and change its back color to detect a stale frame.
    material(back, diffuse, blue);
    front_face(cw);
    draw_arrays(GL_TRIANGLES, 3, 3);
    swap(context);
    RGBColor array_pixel;
    GetCPixel(32, 38, &array_pixel);
    front_face(ccw);

    disable(normalize);
    disable(light0);
    disable(lighting);
    disable_client(normal_array);
    disable_client(vertex_array);
    const GLenum error = get_error();

    // Inverse-transpose x scaling and normalization give 2/sqrt(5) of the
    // selected channel. The clockwise triangle uses its own back material.
    const Boolean valid = matrix_ok && error == 0 &&
        front_pixel.red >= 0xd000 && front_pixel.red <= 0xf000 &&
        front_pixel.green == 0 && front_pixel.blue == 0 &&
        back_pixel.red == 0 && back_pixel.green >= 0xd000 && back_pixel.green <= 0xf000 &&
        back_pixel.blue == 0;
    tb_log_line(journal, "indexed-lighting=%s matrix=%d error=%lx front=%04x,%04x,%04x back=%04x,%04x,%04x",
                valid ? "pass" : "fail", matrix_ok, (unsigned long)error,
                front_pixel.red, front_pixel.green, front_pixel.blue,
                back_pixel.red, back_pixel.green, back_pixel.blue);
    const Boolean array_ok = array_pixel.red == 0 && array_pixel.green == 0 &&
        array_pixel.blue >= 0xd000 && array_pixel.blue <= 0xf000;
    tb_log_line(journal, "sequential-lighting=%s back=%04x,%04x,%04x",
                array_ok ? "pass" : "fail", array_pixel.red, array_pixel.green, array_pixel.blue);
    DisposePtr(allocation);
    return valid && array_ok;
}

#endif
