// SheepSSL: the guided "Install the SheepStation certificate" page served at
// http://10.0.2.2:4430/ (Guest Tools CA install, #3719 plan step 3).
//
// Why a served page and not an installer that writes the browsers' stores
// (design comparison: docs/dev/SHEEPSSL-BRIDGE-SPIKE.md, "Guest Tools CA
// install"): neither browser's AppleScript dictionary has a certificate
// command; IE5 keeps its CAs in a password-sealed Internet Config preference
// ("SecureStore"); and Navigator's "Certificates" database only exists after
// its profile wizard has run. Each browser's own accept-CA dialog, reached by
// one link served as application/x-x509-ca-cert, is the only install path
// that both browsers already support and that cannot corrupt a profile.
//
// The page is HTML 3.2 in plain ASCII, with no style sheet, script or image,
// because Navigator 4.77 and IE5 must both render it. Every dialog label
// quoted here was read off the 9.2.2 guest (Navigator 4.77, IE 5.0 SR-1);
// re-check them before quoting a different browser build.
//
// Header-only and pure (no I/O): included by sheepssl_policy.cpp, so the page
// is covered by the offline unit test without touching the build files.
#pragma once
#include <string>

#include "sheepssl.h"
#include "sheepssl_policy.h"

namespace sheepssl {

enum class GuideBrowser { Unknown, Navigator, Explorer };

// The browser named by a request head's User-Agent, used only to put the
// visitor's own steps first. Both sections are always on the page, so a wrong
// guess costs a scroll, never a missing instruction.
inline GuideBrowser guide_browser_from_head(const std::string &head)
{
    std::string lower;
    lower.reserve(head.size());
    for (char ch : head) lower += char(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
    const size_t h = lower.find("\nuser-agent:");
    if (h == std::string::npos) return GuideBrowser::Unknown;
    const std::string ua = lower.substr(h, lower.find('\n', h + 1) - h);
    // IE5 says "Mozilla/4.0 (compatible; MSIE 5.0; Mac_PowerPC)".
    if (ua.find("msie") != std::string::npos) return GuideBrowser::Explorer;
    // Navigator 4.x says "Mozilla/4.77 (Macintosh; U; PPC)"; other
    // "compatible" clients are not Navigator.
    if (ua.find("mozilla/4") != std::string::npos && ua.find("compatible") == std::string::npos)
        return GuideBrowser::Navigator;
    return GuideBrowser::Unknown;
}

inline std::string guide_page(const std::string &head, const std::string &ca_der = std::string())
{
    static const char kLink[] =
        "<P><B><A HREF=\"" SHEEPSSL_CA_PATH "\">Install the SheepStation certificate</A></B></P>\r\n";

    const std::string navigator =
        std::string("<HR><A NAME=\"netscape\"></A><H2>Netscape Navigator</H2>\r\n") + kLink +
        "<P>A <I>New Certificate Authority</I> window opens. Then:</P>\r\n<OL>\r\n"
        "<LI>Click <B>Next</B>, and <B>Next</B> again.\r\n"
        "<LI>The window shows the certificate: <I>Certificate for: SheepStation</I>. Click <B>Next</B>.\r\n"
        "<LI>Tick <I>Accept this Certificate Authority for Certifying network sites</I>, then click "
        "<B>Next</B>.\r\n"
        "<LI>Leave the <I>Warn me</I> box unticked and click <B>Next</B>.\r\n"
        "<LI>Type a name, such as <TT>SheepStation</TT>, and click <B>Finish</B>.\r\n"
        "</OL>\r\n"
        "<P>The first time you open a secure page, Navigator says <I>You have requested a secure "
        "document</I>. Click <B>OK</B>, or <B>Don't Show Again</B>.</P>\r\n";

    const std::string explorer =
        std::string("<HR><A NAME=\"explorer\"></A><H2>Internet Explorer</H2>\r\n") + kLink +
        "<P>A window says <I>You have been sent a Certificate Authority</I>. Then:</P>\r\n<OL>\r\n"
        "<LI>Click <B>View Certificate Authority</B>.\r\n"
        "<LI>Tick <I>I have verified that the Certificate is not a forgery</I> and <I>I trust the "
        "Issuer to verify Internet security</I>, then click <B>Accept</B>.\r\n"
        "<LI>Internet Explorer asks for a <I>certificate password</I> three times: to define it, to "
        "confirm it, and to add the certificate. You can leave it empty: click <B>OK</B> each "
        "time.\r\n"
        "<LI>Click <B>OK</B> when it says the Certificate Authority has been added successfully.\r\n"
        "</OL>\r\n"
        "<P>From then on, Internet Explorer asks for this certificate password the first time it "
        "opens a secure page after it starts. If you left it empty, just click <B>OK</B>. This is "
        "how Internet Explorer protects its certificates; SheepStation cannot turn it off. "
        "Internet Explorer may also say <I>You are entering a page which is secure</I>; click "
        "<B>OK</B>.</P>\r\n";

    const GuideBrowser who = guide_browser_from_head(head);
    std::string greeting, sections;
    if (who == GuideBrowser::Explorer) {
        greeting = "<P>You are using <B>Internet Explorer</B>; its steps come first.</P>\r\n";
        sections = explorer + navigator;
    } else {
        if (who == GuideBrowser::Navigator)
            greeting = "<P>You are using <B>Netscape Navigator</B>; its steps come first.</P>\r\n";
        sections = navigator + explorer;
    }

    std::string fp_section;
    std::string sha1_tbs, md5_der;
    if (!ca_der.empty() && ca_fingerprints(ca_der, sha1_tbs, md5_der)) {
        fp_section =
            "<HR><H2>Certificate fingerprints</H2>\r\n"
            "<P>Compare these with what your browser shows:</P>\r\n"
            "<UL>\r\n"
            "<LI>Internet Explorer (Fingerprint): <TT>" + sha1_tbs + "</TT>\r\n"
            "<LI>Netscape (More Info, Certificate Fingerprint): <TT>" + md5_der + "</TT>\r\n"
            "</UL>\r\n";
    }

    return std::string(
               "<HTML><HEAD><TITLE>Install the SheepStation certificate</TITLE></HEAD><BODY>\r\n"
               "<H1>Install the SheepStation certificate</H1>\r\n"
               "<P>To open <TT>https://</TT> web sites, each web browser on this Mac needs the "
               "SheepStation certificate. Install it once in each browser you use. It takes about a "
               "minute, and you do not need to change any other settings.</P>\r\n") +
           greeting + sections +
           "<HR><H2>Check that it works</H2>\r\n"
           "<P>Open <A HREF=\"https://example.com/\">https://example.com/</A>. The page should "
           "appear with a closed padlock and no warning.</P>\r\n"
           "<HR><H2>Remove the certificate</H2>\r\n<UL>\r\n"
           "<LI><B>Netscape Navigator:</B> click the <B>Security</B> button in the toolbar, then "
           "<B>Signers</B> under Certificates. Select the name you typed (such as "
           "<I>SheepStation</I>) and click <B>Delete</B>.\r\n"
           "<LI><B>Internet Explorer:</B> choose <B>Edit &gt; Preferences</B>, then <B>Security</B> "
           "under Web Browser. In the Certificate Authorities list, select <I>SheepStation Local "
           "CA</I> and click <B>Delete</B>.\r\n"
           "</UL>\r\n" +
           fp_section +
           "<HR><H2>About this certificate</H2>\r\n"
           "<P>SheepStation made this certificate on the computer it runs on, and only browsers you "
           "install it in trust it. SheepStation checks every real site with the host's own "
           "security settings before showing it here. If a site cannot be checked, you see a "
           "SheepStation page that says so, instead of the site.</P>\r\n"
           "<P>The padlock in your browser describes the connection to SheepStation, not to the "
           "site itself.</P>\r\n"
           "</BODY></HTML>\r\n";
}

} // namespace sheepssl
