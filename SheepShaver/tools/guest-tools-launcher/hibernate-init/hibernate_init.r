/* Resource definition for "SheepStation Hibernate" System Extension ('INIT'/'NSGT'). */
type 'INIT' {
    hex string;
};

type 'NSHP' {
    hex string;
};

resource 'INIT' (128, "SheepStation Hibernate", sysheap, locked, preload) {
    $$read("hibernate_init.code.bin")
};

resource 'NSHP' (128, "SheepStation Hibernate PPC", sysheap, purgeable) {
    $$read("hibernate_patch.pef")
};
