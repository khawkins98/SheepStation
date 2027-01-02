/*
 * "Install Certificate": the SheepStation Guest Tools launcher (#3719, #3757).
 *
 * Why this program exists: the disc's "Install in Netscape" / "Install in Internet Explorer"
 * documents open by creator code, and on a fresh Mac OS 9.2.2 install the Finder's Desktop
 * Database lists neither browser until the Finder has shown the browser in a window
 * (measured: docs/dev/SHEEPSSL-BRIDGE-SPIKE.md, "The Guest Tools disc"). This program finds
 * the browser itself and hands it the matching install document, so the first double-click
 * works.
 *
 * What it does, and deliberately nothing more:
 *   1. Finds Netscape Navigator/Communicator (APPL, creator MOSS) and Internet Explorer
 *      (APPL, creator MSIE) via gt_find_app (Desktop DB first, then PBCatSearch).
 *   2. If both exist, defaults to a guided "Both" flow (Netscape first, pause for the user
 *      to finish Netscape's CA wizard, then Internet Explorer 5) with "Choose One..." as an
 *      alternative; if only one exists, opens it directly; if none, says so plainly.
 *   3. Sends the browser an Open Documents event for the install document beside this program
 *      (gt_open_document_in_app), taking the browser to its own accept-CA dialog.
 *
 * It never opens, reads or writes any browser profile or certificate file: every certificate
 * change is the browser's own dialog, answered by the user. It writes nothing to disk.
 */
#include "guest_tools_common.h"

enum { kNavigator = 0, kExplorer = 1 };

typedef struct {
    OSType creator;
    const unsigned char *document; /* Pascal string: install document beside this program */
    FSSpec app;
    Boolean found;
} Browser;

static Browser gBrowsers[2] = {
    {'MOSS', "\pInstall in Netscape", {0}, false},
    {'MSIE', "\pInstall in Internet Explorer", {0}, false},
};

static Boolean resolve_install_doc(int idx, FSSpec *doc)
{
    if (gt_document_beside_me(gBrowsers[idx].document, doc) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pThe install documents were not found beside this program. Run it from the "
                 "SheepStation Guest Tools disc.",
                 NULL);
        return false;
    }
    return true;
}

static Boolean open_browser_doc(int idx, const FSSpec *doc)
{
    if (gt_open_document_in_app(gBrowsers[idx].creator, &gBrowsers[idx].app, doc) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pThe web browser could not be opened. Open it yourself, then go to "
                 "10.0.2.2:4430 to install the certificate.",
                 NULL);
        return false;
    }
    return true;
}

static int choose_single_browser(void)
{
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    memset(&p, 0, sizeof p);
    p.movable = false;
    p.defaultText = (ConstStringPtr) "\pNetscape";
    p.cancelText = (ConstStringPtr) "\pCancel";
    p.otherText = (ConstStringPtr) "\pInternet Explorer";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert,
                      (ConstStringPtr) "\pInstall the SheepStation certificate in which web browser?",
                      (ConstStringPtr) "\pRun this again afterwards to install it in the other browser too.",
                      &p, &item) != noErr) {
        return -1;
    }
    if (item == kAlertStdAlertOKButton) return kNavigator;
    if (item == kAlertStdAlertOtherButton) return kExplorer;
    return -1;
}

/*
 * Open Netscape first, then pause in a movable alert before launching Internet Explorer 5.
 * Launching both back-to-back would have IE5 steal focus while the user is still clicking
 * through Netscape's New Certificate Authority wizard; yielding briefly via gt_yield_ticks
 * (enabled by canBackground in install_certificate.r) lets Netscape switch to the front
 * before our Continue alert appears in the background layer.
 */
static Boolean install_both_browsers(void)
{
    FSSpec nav_doc, ie_doc;
    AlertStdAlertParamRec p;
    SInt16 item = 0;

    if (!resolve_install_doc(kNavigator, &nav_doc) || !resolve_install_doc(kExplorer, &ie_doc)) {
        return false;
    }

    if (gt_open_document_in_app(gBrowsers[kNavigator].creator,
                                &gBrowsers[kNavigator].app, &nav_doc) != noErr) {
        if (!gt_confirm((ConstStringPtr) "\pNetscape Navigator could not be opened.",
                        (ConstStringPtr) "\pOpen Netscape yourself and go to 10.0.2.2:4430, or "
                                         "continue to open Internet Explorer 5.",
                        (ConstStringPtr) "\pContinue to IE",
                        (ConstStringPtr) "\pCancel")) {
            return false;
        }
        return open_browser_doc(kExplorer, &ie_doc);
    }

    gt_yield_ticks(45);

    memset(&p, 0, sizeof p);
    p.movable = true;
    p.defaultText = (ConstStringPtr) "\pContinue";
    p.cancelText = (ConstStringPtr) "\pSkip IE";
    p.defaultButton = kAlertStdAlertOKButton;
    p.cancelButton = kAlertStdAlertCancelButton;
    p.position = kWindowDefaultPosition;
    if (StandardAlert(kAlertNoteAlert,
                      (ConstStringPtr) "\pNetscape Navigator should now display the certificate install page.",
                      (ConstStringPtr) "\pFinish accepting the certificate in Netscape, then click "
                                       "Continue to open Internet Explorer 5.",
                      &p, &item) != noErr ||
        item != kAlertStdAlertOKButton) {
        /* Netscape was already opened with the certificate install page. */
        return true;
    }

    open_browser_doc(kExplorer, &ie_doc);
    return true;
}

int main(void)
{
    FSSpec doc;
    short i;
    Boolean opened = false;

    gt_init_toolbox();

    if (!gt_boot_volume_is_writable()) {
        gt_alert(kAlertStopAlert,
                 "\pStartup disk is read-only.",
                 "\pCannot install the SheepStation certificate while started from a locked disc. "
                 "Start up from your Mac OS 9.2.2 hard disk first.");
        return 0;
    }

    for (i = 0; i < 2; i++) {
        gBrowsers[i].found = gt_find_app(gBrowsers[i].creator, &gBrowsers[i].app);
    }

    if (gBrowsers[kNavigator].found && gBrowsers[kExplorer].found) {
        AlertStdAlertParamRec p;
        SInt16 item = 0;
        memset(&p, 0, sizeof p);
        p.movable = false;
        p.defaultText = (ConstStringPtr) "\pBoth";
        p.cancelText = (ConstStringPtr) "\pCancel";
        p.otherText = (ConstStringPtr) "\pChoose One...";
        p.defaultButton = kAlertStdAlertOKButton;
        p.cancelButton = kAlertStdAlertCancelButton;
        p.position = kWindowDefaultPosition;
        if (StandardAlert(kAlertNoteAlert,
                          (ConstStringPtr) "\pInstall the SheepStation certificate in Netscape and Internet Explorer?",
                          (ConstStringPtr) "\pBoth browsers were found. Click Both to set up "
                                           "Netscape first, then Internet Explorer 5.",
                          &p, &item) != noErr) {
            return 0;
        }
        if (item == kAlertStdAlertOKButton) {
            opened = install_both_browsers();
        } else if (item == kAlertStdAlertOtherButton) {
            int choice = choose_single_browser();
            if (choice >= 0 && resolve_install_doc(choice, &doc)) {
                opened = open_browser_doc(choice, &doc);
            }
        }
        if (opened) {
            gt_emit_guest_tools_installed(0UL, true, false);
        }
        return 0;
    }

    if (gBrowsers[kNavigator].found) {
        if (resolve_install_doc(kNavigator, &doc)) opened = open_browser_doc(kNavigator, &doc);
    } else if (gBrowsers[kExplorer].found) {
        if (resolve_install_doc(kExplorer, &doc)) opened = open_browser_doc(kExplorer, &doc);
    } else {
        gt_alert(kAlertStopAlert,
                 "\pThis Mac has neither Netscape Navigator nor Internet Explorer, so there is no "
                 "browser to install the SheepStation certificate in.",
                 NULL);
    }
    if (opened) {
        gt_emit_guest_tools_installed(0UL, true, false);
    }
    return 0;
}
