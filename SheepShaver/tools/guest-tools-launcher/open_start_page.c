/*
 * "Open Start Page": SheepStation Classic Web Starter launcher.
 *
 * Double-clicking "Start Page.html" directly on a fresh Mac OS 9.2.2 install can fail
 * because Finder's Desktop Database does not index Netscape Navigator (MOSS) until the
 * user opens its folder. This helper locates "Start Page.html" beside itself, finds
 * Netscape Navigator (MOSS) and/or Internet Explorer (MSIE) via Desktop DB + catalog search,
 * lets the user choose if both exist, and hands "Start Page.html" to the browser.
 */
#include "guest_tools_common.h"

int main(void)
{
    FSSpec doc;
    FSSpec nav_app, ie_app;
    Boolean has_nav, has_ie;
    OSType target_creator;
    const FSSpec *target_app;

    gt_init_toolbox();

    if (gt_document_beside_me("\pStart Page.html", &doc) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\p\"Start Page.html\" was not found beside this program.",
                 "\pRun Open Start Page from the Classic Web Starter folder on the "
                 "SheepStation Guest Tools disc.");
        return 0;
    }

    has_nav = gt_find_app('MOSS', &nav_app);
    has_ie = gt_find_app('MSIE', &ie_app);

    if (has_nav && has_ie) {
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
                          (ConstStringPtr) "\pOpen \"Start Page.html\" in which web browser?",
                          (ConstStringPtr) "\pNetscape Navigator and Internet Explorer 5 are "
                                           "both installed on this Mac.",
                          &p, &item) != noErr) {
            return 0;
        }
        if (item == kAlertStdAlertOKButton) {
            target_creator = 'MOSS';
            target_app = &nav_app;
        } else if (item == kAlertStdAlertOtherButton) {
            target_creator = 'MSIE';
            target_app = &ie_app;
        } else {
            return 0;
        }
    } else if (has_nav) {
        target_creator = 'MOSS';
        target_app = &nav_app;
    } else if (has_ie) {
        target_creator = 'MSIE';
        target_app = &ie_app;
    } else {
        gt_alert(kAlertStopAlert,
                 "\pNeither Netscape Navigator nor Internet Explorer was found.",
                 "\pInstall or open Netscape Navigator or Internet Explorer, then open "
                 "\"Start Page.html\" from the Classic Web Starter folder.");
        return 0;
    }

    if (gt_open_document_in_app(target_creator, target_app, &doc) != noErr) {
        gt_alert(kAlertStopAlert,
                 "\pThe web browser could not be opened.",
                 "\pOpen Netscape Navigator or Internet Explorer yourself, then choose File > Open "
                 "to view \"Start Page.html\".");
    }
    return 0;
}
