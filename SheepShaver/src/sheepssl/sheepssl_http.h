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
//   - when apply() declines, the response goes out exactly as received;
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

// What a transform makes of a held body.
struct BodyRewrite {
    std::string body;
    // Header fields to set on the rewritten head: each existing line with
    // that field name is replaced in place (the first; later duplicates are
    // dropped), or the field is appended when absent. Framing fields
    // (Content-Length, Transfer-Encoding, Trailer) are ignored here: the
    // stream always writes those itself.
    std::vector<std::pair<std::string, std::string>> set_headers;
    // Appended to the "<name>=rewritten ..." event, e.g. "escaped=3 replaced=0".
    std::string detail;
};

class BodyTransform {
public:
    virtual ~BodyTransform() {}
    // The event prefix: "<name>=rewritten ...", "<name>=skipped ...".
    virtual const char *name() const = 0;
    // A request head on its way upstream. A transform may rewrite it (e.g.
    // drop Accept-Encoding so its responses arrive in identity encoding);
    // the default forwards it unchanged.
    virtual std::string request_head(const std::string &head) const { return head; }
    // Does this transform own a final response with a body? head is the
    // response head exactly as received.
    virtual bool wants(int status, const std::string &head) const = 0;
    // The largest body this transform holds; a larger one streams unchanged.
    virtual size_t body_max() const = 0;
    // Returns true with rw filled when the body changes. Returns false to
    // relay the response exactly as received; a non-empty why is logged as
    // "<name>=skipped reason=<why> ...", an empty one means "nothing to do".
    // content_type is the response's first Content-Type value ("" if none).
    virtual bool apply(const std::string &body, const std::string &content_type, BodyRewrite &rw,
                       std::string &why) const = 0;
};

// ------------------------------------------------------------ response stream

class ResponseStream {
public:
    // Transforms in priority order; not owned, and must outlive the stream.
    explicit ResponseStream(std::vector<const BodyTransform *> transforms);
    // One request head on its way upstream: passed through every transform's
    // request_head() in order, recorded (responses arrive in request order),
    // and returned as the bytes to send.
    std::string request(const std::string &head);
    // Records one forwarded request head as is (no transform rewrite).
    void on_request(const std::string &head);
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

    std::vector<const BodyTransform *> transforms_;
    State state_ = State::head;
    std::deque<bool> pending_; // per forwarded request: true when it was HEAD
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
