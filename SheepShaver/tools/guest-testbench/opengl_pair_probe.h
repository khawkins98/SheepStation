#ifndef SHEEPSTATION_OPENGL_PAIR_PROBE_H
#define SHEEPSTATION_OPENGL_PAIR_PROBE_H

/* Hosted GL allows one context per library connection. Use two independent
 * window ports and rebind the same context. The current QuickDraw port is
 * intentionally the other window when we swap. */
static Boolean probe_window_pair(TbLog *journal, WindowPtr left, WindowPtr right,
                                 AGLContext context, FnAglSetDrawable set_drawable,
                                 FnAglSwapBuffers swap, FnGlClearColor clear_color,
                                 FnGlClear clear)
{
    WindowPtr ports[2] = {left, right};
    const RGBColor markers[2][2] = {
        {{0xffff, 0, 0}, {0, 0xffff, 0}},
        {{0, 0, 0xffff}, {0xffff, 0xffff, 0}}
    };
    for (unsigned frame = 0; frame < 2; ++frame) {
        for (unsigned target = 0; target < 2; ++target) {
            SetPort(ports[1 - target]);
            if (!set_drawable(context, (CGrafPtr)ports[target]))
                return false;
            const RGBColor marker = markers[frame][target];
            clear_color(marker.red ? 1 : 0, marker.green ? 1 : 0, marker.blue ? 1 : 0, 1);
            clear(GL_COLOR_BUFFER_BIT);
            swap(context);
        }
        // Both windows must survive the second presentation. A single
        // sample from the latest drawable would miss a write to its peer.
        for (unsigned port = 0; port < 2; ++port) {
            const RGBColor expected = markers[frame][port];
            RGBColor pixel = {0, 0, 0};
            SetPort(ports[port]);
            GetCPixel(64, 64, &pixel);
            tb_log_line(journal, "pair frame=%u port=%u rgb=%04x,%04x,%04x", frame, port,
                        pixel.red, pixel.green, pixel.blue);
            if (pixel.red != expected.red || pixel.green != expected.green ||
                pixel.blue != expected.blue)
                return false;
        }
    }
    return true;
}

#endif
