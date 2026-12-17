/* Resource definition for "SheepStation Pointer" System Extension ('INIT'/'NSGT'). */
type 'INIT' {
    hex string;
};

type 'NSPT' {
    hex string;
};

resource 'INIT' (128, "SheepStation Pointer", sysheap, locked, preload) {
    $$read("pointer_init.code.bin")
};

resource 'NSPT' (128, "SheepStation Pointer PPC", sysheap, purgeable) {
    $$read("pointer_patch.pef")
};
