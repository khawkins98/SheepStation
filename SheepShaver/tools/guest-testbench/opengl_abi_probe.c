#include <stdint.h>
#include "testbench_io.h"
#include "opengl_abi_fragment.h"
#ifdef OPENGL_TRIANGLE_PROBE
#include "opengl_triangle_probe.h"
#endif

/* The pinned Multiverse headers omit these CFM constants. The private
 * copy proves the supplied fragment even when Apple OpenGLLibrary is loaded. */
enum {
    kPrivateCopy = 5,
    kTransitionVector = 2,
    kOpenGLEntryWord = 0x28e0,
    kGLMaxTextureSize = 0x0d33
};

typedef void (*GetInteger)(unsigned long, long *);

int main(void)
{
    // Flush each stage before the next CFM call so a crash leaves a receipt.
    TbLog journal;
#ifdef OPENGL_TRIANGLE_PROBE
    gt_init_toolbox();
#endif
    if (!tb_log_open(&journal, "opengl_abi_probe.txt", 1))
        return 1;
    tb_log_line(&journal, "app-entry");
    const UInt32 entry = *(volatile const UInt32 *)(uintptr_t)kOpenGLEntryWord;
    tb_log_line(&journal, "entry-word=%08lx", (unsigned long)entry);
    ConnectionID connection;
    Ptr main_address;
    Str255 error_name;
    ConstStr63Param fragment_name = "\pSheepRazor OpenGL ABI";
    const OSErr open_error = GetMemFragment(kFragment, sizeof kFragment, fragment_name,
                                           kPrivateCopy, &connection, &main_address, error_name);
    tb_log_line(&journal, "getmemfragment=%d", (int)open_error);
    if (open_error == noErr) {
        Ptr query_address;
        SymClass symbol_class;
        ConstStr255Param query_name = "\pglGetIntegerv";
        const OSErr find_error = FindSymbol(connection, query_name, &query_address, &symbol_class);
        tb_log_line(&journal, "findsymbol=%d", (int)find_error);
        if (find_error == noErr && query_address != NULL && symbol_class == kTransitionVector) {
            GetInteger query = (GetInteger)query_address;
            long value = -1;
            query(kGLMaxTextureSize, &value);
            tb_log_line(&journal, "guest-query=%ld", value);
        }
#ifdef OPENGL_TRIANGLE_PROBE
#ifdef OPENGL_DIRECT_PROBE
        (void)probe_triangle(connection, &journal, true);
#else
        (void)probe_triangle(connection, &journal, false);
#endif
#endif
        const OSErr close_error = CloseConnection(&connection);
        tb_log_line(&journal, "closeconnection=%d", (int)close_error);
    }
    tb_log_line(&journal, "app-exit");
    tb_log_close(&journal);
    return 0;
}
