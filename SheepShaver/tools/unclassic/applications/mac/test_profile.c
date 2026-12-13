#include "profile.h"
#include <assert.h>

int main(void)
{
    const uint32_t web = 0x55635762, calc = 0x55634361;
    assert(profileSlot(web, "1WUcWb", 6) == 'W');
    assert(profileSlot(calc, "1CUcCa", 6) == 'C');
    assert(!profileSlot(web, "1CUcCa", 6));
    assert(!profileSlot(calc, "1WUcWb", 6));
    assert(!profileSlot(web, "1CUcWb", 6));
    assert(!profileSlot(web, "2WUcWb", 6));
    assert(!profileSlot(web, "1WUcWb", 7));
    assert(!profileSlot(web, "1W", 2));
    assert(!profileSlot(web, NULL, 6));
    assert(!profileSlot(0, "1WUcWb", 6));
    return 0;
}
