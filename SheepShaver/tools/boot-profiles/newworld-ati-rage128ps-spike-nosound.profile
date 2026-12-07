# Diagnostic arm of newworld-ati-rage128ps-spike with guest sound output OFF.
# Purpose (#888): discriminate whether the Deus Ex quit hang is owned by the
# audio rail at all. The game's quit path parks in its own ZSS_FreeSFX scan
# waiting for its SFX command queue to drain; with `nosound true` the emulator
# never opens an audio device, so a quit that now completes implicates the
# audio rail, and a quit that still hangs exonerates it.
# Graphics gates are inherited unchanged so this stays comparable to the parent.
INHERIT=newworld-ati-rage128ps-spike
PREFS=SheepShaver/tools/prefs-templates/newworld-ati-hardcursor-nosound.prefs
LABEL='newworld-ati-rage128ps-spike-nosound'
