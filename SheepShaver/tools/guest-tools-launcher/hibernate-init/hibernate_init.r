/* Resource definitions for SheepStation Hibernate System Extension ('INIT' 128). */
#include "Types.r"

type 'INIT' {
    hex string;
};

resource 'INIT' (128, "SheepStation Hibernate", sysheap, locked, preload) {
    $$read("hibernate_init.code.bin")
};

resource 'vers' (1) {
    0x01, 0x00, release, 0x00,
    verUS,
    "1.0",
    "1.0, SheepStation Hibernate"
};
