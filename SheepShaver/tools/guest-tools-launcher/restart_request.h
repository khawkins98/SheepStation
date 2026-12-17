#ifndef GT_RESTART_REQUEST_H
#define GT_RESTART_REQUEST_H

/* Report an actual mutation to this tool's own launcher. Wait for acknowledgement
 * before exiting so the wizard cannot miss a fast child's last event. Standalone
 * launches and older wizards retain their local restart instructions. */
static Boolean gt_notify_launcher(AEEventID message)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    ProcessInfoRec info;
    AEAddressDesc target = {typeNull, NULL};
    AppleEvent event = {typeNull, NULL}, reply = {typeNull, NULL};
    OSErr err;
    long result = -1;
    DescType type;
    Size size;
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    if (GetProcessInformation(&me, &info) != noErr) return false;
    ProcessSerialNumber parent = info.processLauncher;
    if (GetProcessInformation(&parent, &info) != noErr || info.processSignature != 'NSGT')
        return false;
    err = AECreateDesc(typeProcessSerialNumber, &parent, sizeof parent, &target);
    if (!err) err = AECreateAppleEvent('NSGT', message, &target, kAutoGenerateReturnID,
                                      kAnyTransactionID, &event);
    if (!err) err = AESend(&event, &reply, kAEWaitReply, kAENormalPriority, 150, NULL, NULL);
    if (!err) err = AEGetParamPtr(&reply, keyDirectObject, 'long', &type,
                                  (Ptr)&result, sizeof result, &size);
    AEDisposeDesc(&reply);
    AEDisposeDesc(&event);
    AEDisposeDesc(&target);
    return !err && result == 1;
}

static inline Boolean gt_defer_restart(void)
{
    return gt_notify_launcher('rReq');
}

/* New wizards acknowledge the outcome and the restart together. Version
 * 10 can still defer a restart without knowing which change took place. */
static inline Boolean gt_extension_changed(AEEventID result)
{
    return gt_notify_launcher(result) || gt_defer_restart();
}
#endif
