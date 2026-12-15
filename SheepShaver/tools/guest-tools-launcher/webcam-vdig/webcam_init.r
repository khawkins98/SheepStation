/* Resource definition for "SheepStation Webcam" System Extension ('INIT'/'NSGT'). */
type 'INIT' {
    hex string;
};

type 'NSWC' {
    hex string;
};

resource 'INIT' (128, "SheepStation Webcam", sysheap, locked, preload) {
    $$read("webcam_init.code.bin")
};

resource 'NSWC' (128, "SheepStation Webcam PPC", sysheap, purgeable) {
    $$read("webcam_vdig.pef")
};
