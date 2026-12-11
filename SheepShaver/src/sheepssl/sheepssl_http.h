// SheepSSL: HTTP/1.x response framing with pluggable body transforms (#47).
//
// ResponseStream follows the response stream of one kept-alive bridged
// connection (RFC 7230 3.3.3 message framing) and hands whole bodies to an
// ordered list of BodyTransform rules. It owns everything that is about HTTP
// rather than about a content type: the status line, interim 1xx, bodiless
// responses (HEAD, 204, 304), Content-Length, chunked (extensions and
// trailers), close-delimited bodies, request/response pairing, and the head
// rewrite once a body changes. Content policy (which responses, which cap,
// what the new body is) lives in each transform; the #3756 CSS escape
// (sheepssl_css.h) is the first.
//
// Everything here is pure (no TLS, no I/O) so the offline unit test and its
// mutants cover it; sheepssl_bridge.cpp only feeds bytes in and writes the
// output out.
//
// Deliberate bounds (each unit-tested):
//   - a transform is offered only a final response with a body. The first
//     transform whose wants() returns true owns it; later ones are never asked;
//   - an owned response is held only when it has no obs-fold header line, no
//     Content-Encoding other than identity, no transfer coding but a single
//     "chunked", no Content-Range, and (for a known Content-Length) a length
//     within the owner's body_max(). Otherwise it streams through unchanged
//     with one "<name>=skipped" event;
//   - a held body that passes body_max() (or, chunked, whose raw bytes pass
//     twice that) is released unchanged as it stands, then streams on;
//   - when apply() declines, its output passes the owner's out_max(), or it
//     asks to set a header with CR, LF or NUL in it, the response goes out
//     exactly as received;
//   - any framing the parser cannot follow exactly switches the connection to
//     raw passthrough for good, so a parser gap degrades to today's relay,
//     never to a corrupted stream.
#pragma once
#include <cstddef>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace sheepssl {

// ------------------------------------------------------------ header helpers

// Every header line of a head, after the start line, without its line ending.
std::vector<std::string> header_lines(const std::string &head);
// The lower-cased, trimmed field name of a header line ("" when it has no colon).
std::string field_name(const std::string &line);
// The trimmed values of every header line named `name` (lower case), in order.
std::vector<std::string> values_of(const std::string &head, const char *name);
// The lower-cased media type of a Content-Type value ("text/css; x" -> "text/css").
std::string media_type(const std::string &content_type);
// The charset parameter of a Content-Type value, unquoted; "" if none.
std::string charset_param(const std::string &content_type);

// ------------------------------------------------------------ body transforms

// The request a response answers, recorded when its head went upstream.
struct Request {
    std::string method;   // "GET", "HEAD", ... as the guest wrote it
    std::string target;   // the request-target as sent upstream
    // The absolute URL the guest asked for, as the bridge fetched it: the
    // stream's origin (https:// + the bridge-validated upstream host, with
    // the port when it is not 443) + the target's path and query. Nothing of
    // it comes from the request's Host field or from the authority of an
    // absolute-form target: those are guest bytes the bridge did not connect
    // to. "" when the stream has no origin or the target is neither
    // origin-form ("/...") nor absolute-form ("scheme://authority[/...]",
    // scheme letters only, so "/r?u=https://x/" stays origin-form).
    std::string url;
    // Per-request marks set by request_head() hooks (e.g. a "show the
    // original" opt-out), read back by the same or a later transform.
    std::vector<std::string> flags;
    bool head() const { return method == "HEAD"; }
    bool has_flag(const char *f) const;
};

// What a transform makes of a held body.
struct BodyRewrite {
    std::string body;
    // Header fields to set on the rewritten head: each existing line with
    // that field name is replaced in place (the first; later duplicates are
    // dropped), or the field is appended when absent. Framing fields
    // (Content-Length, Transfer-Encoding, Trailer) are ignored here: the
    // stream always writes those itself. A name or value holding CR, LF or
    // NUL (or an empty name, or a name with a colon) would let a transform
    // forge header lines, so the whole rewrite is refused and the response
    // is relayed as received ("<name>=skipped reason=bad-header ...").
    std::vector<std::pair<std::string, std::string>> set_headers;
    // Header fields to remove from the rewritten head (case-insensitive),
    // e.g. validators (ETag, Last-Modified, Content-MD5, Digest) that would
    // otherwise describe the original bytes. Framing fields are ignored.
    std::vector<std::string> drop_headers;
    // Appended to the "<name>=rewritten ..." event, e.g. "escaped=3 replaced=0".
    std::string detail;
};

class BodyTransform {
public:
    virtual ~BodyTransform() {}
    // The event prefix: "<name>=rewritten ...", "<name>=skipped ...".
    virtual const char *name() const = 0;
    // A request head on its way upstream. A transform may rewrite it (e.g.
    // drop Accept-Encoding so its responses arrive in identity encoding)
    // and mark req.flags; the default forwards it unchanged. req.method,
    // target and url describe the head as it arrived at this hook.
    virtual std::string request_head(const std::string &head, Request &req) const
    {
        (void)req;
        return head;
    }
    // Does this transform own a final response with a body? head is the
    // response head exactly as received.
    virtual bool wants(const Request &req, int status, const std::string &head) const = 0;
    // The largest body this transform holds; a larger one streams unchanged.
    virtual size_t body_max() const = 0;
    // The largest rewritten body the stream will send; a larger result is
    // refused ("<name>=skipped reason=output-too-large ...") and the
    // response is relayed as received.
    virtual size_t out_max() const = 0;
    // Returns true with rw filled when the body changes. Returns false to
    // relay the response exactly as received; a non-empty why is logged as
    // "<name>=skipped reason=<why> ...", an empty one means "nothing to do".
    // content_type is the response's first Content-Type value ("" if none).
    virtual bool apply(const Request &req, const std::string &body, const std::string &content_type,
                       BodyRewrite &rw, std::string &why) const = 0;
};

// ------------------------------------------------------------ response stream

class ResponseStream {
public:
    // Transforms in priority order; not owned, and must outlive the stream.
    // upstream_host/port: the name and port the bridge connected to and
    // verified (choose_upstream_host); they make Request::url. A name that
    // fails host_name_ok(), or port 0, leaves every url empty.
    explicit ResponseStream(std::vector<const BodyTransform *> transforms, const std::string &upstream_host = "",
                            unsigned upstream_port = 443);
    // One request head on its way upstream: passed through every transform's
    // request_head() in order, recorded (responses arrive in request order),
    // and returned as the bytes to send. With events, each flag a transform's
    // hook adds is reported as "<name>=<flag>" (e.g. "html_simplify=original"),
    // so the log shows a per-request opt-out even when no response is held.
    std::string request(const std::string &head, std::vector<std::string> *events = nullptr);
    // Records one forwarded request head as is (no transform rewrite).
    // Returns false, recording nothing, once the stream has stopped
    // interpreting (passthrough, or more than kPendingMax unanswered), so a
    // long kept-alive connection cannot grow the queue without bound.
    bool on_request(const std::string &head);
    // Upstream bytes. Appends what the guest should receive to out, and one
    // log fragment per transform decision to events ("css_escape=rewritten ...").
    void feed(const char *data, size_t len, std::string &out, std::vector<std::string> &events);
    // Upstream EOF: completes a close-delimited body, flushes anything held.
    void finish(std::string &out, std::vector<std::string> &events);
    bool passthrough() const { return state_ == State::passthrough; }

    // Bounds on what the parser holds before it gives up and relays raw.
    static constexpr size_t kHeadMax = 64 * 1024;
    static constexpr size_t kLineMax = 4096;   // chunk-size and trailer lines
    static constexpr size_t kPendingMax = 64;  // requests awaiting a response

private:
    enum class State { head, body_length, chunk_size, chunk_data, chunk_crlf, chunk_trailer, body_close, passthrough };
    void start_response(std::string &out, std::vector<std::string> &events);
    void raw_bytes(const char *d, size_t n, std::string &out);
    void abandon_held(std::string &out, std::vector<std::string> &events, const char *reason);
    void end_response(std::string &out, std::vector<std::string> &events);
    void give_up(std::string &out);

    Request parse_request(const std::string &head) const;

    std::vector<const BodyTransform *> transforms_;
    std::string origin_; // "https://host[:port]", or "" (no url)
    State state_ = State::head;
    std::deque<Request> pending_; // per forwarded request, in order
    Request req_;                 // the request the current response answers
    bool lost_ = false;        // more than kPendingMax unanswered requests
    std::string head_;         // response head being read
    std::string line_;         // chunk-size or trailer line being read
    unsigned long long left_ = 0;
    // The response being held for a transform: its owner, its head, its
    // bytes exactly as received (framing included, relayed if the rewrite
    // does not apply) and its de-chunked body.
    const BodyTransform *held_ = nullptr;
    std::string held_head_, raw_, body_, content_type_, framing_;
};

} // namespace sheepssl
